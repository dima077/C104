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

#include "wlfs2-physical.h"
#include "wlfs2-ecc.h"
#include "wlfs2-memory.h"
#include "wlfs_splay.h"

typedef struct SlotCacheEntry_struct SlotCacheEntry;

#define PAGE_SIZE (1024 * 16)
#define SLOTS_PER_PAGE (PAGE_SIZE / 512)

struct PhysicalStorageOpStruct
{
    /* Returns true iff the block is bad */
    fdbool (*checkbadblock)(PhysicalStorage *, Block);

    /* Returns true on success, false on failure */
    fdbool (*writeclusterheader)(PhysicalStorage *, Cluster, LogBlockCount, Cluster, size_t, ClusterType, ImageGeneration, uint64_t, ClusterGeneration *);

    /* Returns true on success, false on failure */
    fdbool (*readclusterheader)(PhysicalStorage *, Cluster, LogBlockCount *, Cluster *, size_t *, uint64_t *, ClusterType *, ClusterGeneration *, ImageGeneration *, fdbool *);
    LogBlockCount (*blockslotcount)(PhysicalStorage *, Block);
    fdbool (*acquireslotview)(PhysicalStorage *, Cluster, Slot, SlotCacheEntry **);
    fdbool (*releaseslotview)(PhysicalStorage *, Cluster, Slot, SlotCacheEntry *);
    fdbool (*writeslot)(PhysicalStorage *, Cluster, Slot, const void *, LBN, LogBlockType);
    fdbool (*writeslot_delayed)(PhysicalStorage *, Cluster, Slot, const void *, LBN, LogBlockType);
    fdbool (*flush_delayed_writes)(PhysicalStorage *);
    fdbool (*slotiserased)(PhysicalStorage *, Cluster, Slot);
};

#define MAX_VIEWS (sizeof(unsigned long) * CHAR_BIT)
#define VIEW_SIZE 528
#define MAX_DELAYED_WRITES 16

#ifndef WLFS_PHYS_MAX_BLOCK_RUNS
#define WLFS_PHYS_MAX_BLOCK_RUNS 64
#endif

static INLINE fdbool POWER_OF_TWO(uintmax_t n)
{
    return ((n & (n - 1)) == 0);
}

typedef struct
{
    Cluster c : 48;
    Slot s : 16;
} CacheAddr;


/* --- simple read page cache --- */
static fdbool rc_valid = false;
static Block rc_block;
static FlashPage rc_page;
static uint8_t rc_data[PAGE_SIZE];
static uint8_t rc_spare[SLOTS_PER_PAGE * 16];

struct SlotCacheEntry_struct
{
    /* Raw (ECC-corrected) pSlotEntry */
    uint8_t slotBuffer[VIEW_SIZE];

    /* Unpacked pSlotEntry metadata */
    CacheAddr addr;
    LBN lbn;
    LogBlockType type;

    /* Cache structures */
    struct SlotCacheEntry_struct *up;
    struct SlotCacheEntry_struct *left;
    struct SlotCacheEntry_struct *right;

    struct SlotCacheEntry_struct *lru_next;
    struct SlotCacheEntry_struct *lru_prev;
};

struct flash_block_info_struct
{
    Block first_block;
    Block num_blocks;
    FlashOffset block_size;
    FlashPage block_pages;
    Cluster first_cluster;
    Cluster num_clusters;
    Block blocks_per_cluster;
};

struct PhysicalStorageStruct
{
    FlashDevice *flash;
    BlockSet bbm;
    BlockSet bcm;

    Slot slots_per_cluster;
    struct PhysicalStorageOpStruct opv;

    Block last_new_bad_block;

    ClusterGeneration next_data_generation;
    ClusterGeneration next_dir_generation;
    ClusterGeneration next_erased_generation;

    wlfs_pool slotview_pool;

    SlotCacheEntry *cache_head;
    SlotCacheEntry *cache_tail;
    struct SplayStruct cache_splay;

    uint_fast64_t cache_misses;
    uint_fast64_t cache_hits;

    struct flash_block_info_struct blockruns[WLFS_PHYS_MAX_BLOCK_RUNS];
    size_t num_blockruns;

    size_t pendingCount;
    Block pendingPhysicalBlock;
    FlashPage pendingPage;
    Slot slotIndexInPage_delayed[MAX_DELAYED_WRITES];
    SlotCacheEntry *slotEntry_delayed[MAX_DELAYED_WRITES];
};

static wlfs_pool phys_pool;

fdbool wlfs_phys_initialize_memory(void)
{
    return wlfs_pool_init_for_type(&phys_pool, "PhysicalStorage", PhysicalStorage, 0, true, true);
}

static INLINE LogBlockCount phys_blockslotcount(PhysicalStorage *pPS, Block block);
static INLINE void common_free_pagebuf(PhysicalStorage *pPS, SlotCacheEntry *buf);

static SignedValue PhysViewSplayFunction(Address First, Address Second)
{
    const CacheAddr *addr1, *addr2;
    uint_fast64_t value1, value2;

    addr1 = (const CacheAddr *) First;
    addr2 = (const CacheAddr *) Second;

    value1 = (((uint_fast64_t) addr1->c) << 16) | addr1->s;
    value2 = (((uint_fast64_t) addr2->c) << 16) | addr2->s;

    if (value1 < value2)
        return -1;
    else if (value1 == value2)
        return 0;
    else
        return 1;
}

static const struct SplayDriverStruct PhysViewSplayDriver = {
    offsetof(SlotCacheEntry, left),
    offsetof(SlotCacheEntry, right),
    offsetof(SlotCacheEntry, up),
    offsetof(SlotCacheEntry, addr),
    PhysViewSplayFunction
};

static SlotCacheEntry *slotCache_find(PhysicalStorage *pPS, Cluster cluster, Slot slot)
{
    SlotCacheEntry *ret;
    CacheAddr addr;

    addr.c = cluster;
    addr.s = slot;

    ret = (SlotCacheEntry *) FindInSplayTree(&PhysViewSplayDriver, &pPS->cache_splay, (Address) &addr);

    if (ret)
        pPS->cache_hits++;
    else
        pPS->cache_misses++;

    return ret;
}

static void slotCache_insert(PhysicalStorage *pPS, SlotCacheEntry *pSlotEntry)
{
    /* Insert into the LRU list at the MRU position */
    pSlotEntry->lru_prev   = NULL;
    pSlotEntry->lru_next   = pPS->cache_head;
    pPS->cache_head = pSlotEntry;

    if (pSlotEntry->lru_next)
        pSlotEntry->lru_next->lru_prev = pSlotEntry;
    else
        pPS->cache_tail = pSlotEntry;

    /* Insert into the splay tree */
    InsertIntoSplayTree(&PhysViewSplayDriver, &pPS->cache_splay, (Address) pSlotEntry);
}

static void slotCache_remove(PhysicalStorage *pPS, SlotCacheEntry *pSlotEntry)
{
    /* Remove from the splay tree */
    DeleteFromSplayTree(&PhysViewSplayDriver, &pPS->cache_splay, (Address) &pSlotEntry->addr);

    /* Remove from the LRU list */
    if (pSlotEntry->lru_prev)
        pSlotEntry->lru_prev->lru_next = pSlotEntry->lru_next;
    else
        pPS->cache_head = pSlotEntry->lru_next;

    if (pSlotEntry->lru_next)
        pSlotEntry->lru_next->lru_prev = pSlotEntry->lru_prev;
    else
        pPS->cache_tail = pSlotEntry->lru_prev;
}

static SlotCacheEntry *slotviewcache_steal(PhysicalStorage *pPS)
{
    SlotCacheEntry *ret;

    ret = pPS->cache_tail;

    if (!ret)
        return ret;

    slotCache_remove(pPS, ret);

    return ret;
}

static void slotviewcache_invalidate_cluster(PhysicalStorage *pPS, Cluster cluster)
{
    SlotCacheEntry *pSlotEntry;
    SlotCacheEntry *next = NULL;

    for (pSlotEntry = pPS->cache_head; pSlotEntry; pSlotEntry = next)
    {
        next = pSlotEntry->lru_next;

        if (pSlotEntry->addr.c != cluster)
            continue;

        slotCache_remove(pPS, pSlotEntry);

        /* As long as slotviewcache_remove() didn't modify pSlotEntry's next pointer
         * this method of iteration and removal is valid. */
        WlfsAssert(next == pSlotEntry->lru_next);
        common_free_pagebuf(pPS, pSlotEntry);
    }
}

static INLINE SlotCacheEntry *common_alloc_pagebuf(PhysicalStorage *pPS)
{
    SlotCacheEntry *ret;

    ret = wlfs_pool_alloc(&pPS->slotview_pool);

    if (ret)
        return ret;

    /* The pool is exhausted. We need to steal a pSlotEntry from the pSlotEntry cache */
    return slotviewcache_steal(pPS);
}

static INLINE void common_free_pagebuf(PhysicalStorage *pPS, SlotCacheEntry *buf)
{
    wlfs_pool_free(&pPS->slotview_pool, buf);
}

static const struct flash_block_info_struct *phys_clusterFlashBlockInfo(const PhysicalStorage *pPS, Cluster cluster)
{
    size_t first = 0;
    size_t last  = pPS->num_blockruns - 1;

    /* Binary search the blockruns for the range this cluster is in */
    do
    {
        size_t midp                               = (first + last) / 2;
        const struct flash_block_info_struct *run = &pPS->blockruns[midp];

        if (cluster < run->first_cluster)
            last = midp - 1;
        else if (cluster >= run->first_cluster + run->num_clusters)
            first = midp + 1;
        else
        {
            /* Found it */
            first = last = midp;

            return run;
        }
    }
    while (first <= last);

    return NULL;
}

static const struct flash_block_info_struct *phys_blockflashblockinfo(const PhysicalStorage *pPS, Block block)
{
    size_t first = 0;
    size_t last  = pPS->num_blockruns - 1;

    /* Binary search the blockruns for the range this cluster is in */
    do
    {
        size_t midp                               = (first + last) / 2;
        const struct flash_block_info_struct *run = &pPS->blockruns[midp];

        if (block < run->first_block)
            last = midp - 1;
        else if (block >= run->first_block + run->num_blocks)
            first = midp + 1;
        else
        {
            /* Found it */
            first = last = midp;

            return run;
        }
    }
    while (first <= last);

    return NULL;
}

static void clusterToBlock(PhysicalStorage *pPS, Cluster cluster, Slot slot, Block *block, Slot *page, FlashPage *pFlashPage, FlashOffset *flashpageoffset)
{
    const struct flash_block_info_struct *pBlockInfo;
    Block lblock;
    Slot lpage;
    FlashOffset pages_per_flash_page;

    /* If page == NULL, then find the block number for the very start of the
     * cluster. This is only different in the extreme case where each block
     * is composed of one page. */
    WlfsAssert(block != NULL);
    WlfsAssert(slot == 0 || page != NULL);
    WlfsAssert(slot < phys_clusterslotcount(pPS));

    pBlockInfo = phys_clusterFlashBlockInfo(pPS, cluster);

    WlfsAssert(pBlockInfo != NULL);
    WlfsAssert(cluster >= pBlockInfo->first_cluster);
    WlfsAssert(cluster < pBlockInfo->first_cluster + pBlockInfo->num_clusters);

    lblock = (cluster - pBlockInfo->first_cluster) * pBlockInfo->blocks_per_cluster;
    lblock += pBlockInfo->first_block;
    lpage = slot + 1;

    if (page == NULL)
        lpage = 0;

    lblock += lpage / pBlockInfo->block_pages;
    lpage %= pBlockInfo->block_pages;

    pages_per_flash_page = wlfs2_flash_page_size(pPS->flash, lblock) / 512;
    WlfsAssert(POWER_OF_TWO(pages_per_flash_page));

    *block = lblock;

    if (page)
        *page = lpage;

    if (pFlashPage)
        *pFlashPage = lpage / pages_per_flash_page;

    if (flashpageoffset)
        *flashpageoffset = lpage & (pages_per_flash_page - 1);
}

/* WLFSv2 physical storage layer NAND-specific routines */

#pragma pack(push, 1)

#define FLASH_CLUSTER_MAGIC 0x466c7368
#define WLFS_VERSION 0x00020000

struct nand_flash_cluster_header_struct
{
    uint32_t magic;
    uint32_t version;
    uint32_t logblock_size;
    uint32_t header_length;
    uint64_t cycle_count;
    uint64_t spare_slots;
    uint64_t spare_clusters;
    uint64_t generation;
    uint64_t image_generation;
    uint64_t block_number;
    uint64_t total_blocks;
    uint64_t cluster_number;
    uint64_t total_clusters;
    uint32_t cluster_slots;
    uint16_t type;
    uint16_t header_crc;

    uint64_t pad[51]; /* Pad such that this struct is exactly 512 bytes */
    uint64_t header_ecc;
};

struct nand_flash_cluster_spare_struct
{
    uint64_t reserved1;
    uint64_t reserved2;
};

#define BYTES(bits) (((bits) + 7) / 8)
#define MASK64(bits) ((((uint_fast64_t) 1) << (bits)) - 1)

#define NAND_LBN_OFF		0
#define NAND_LBN_BITS		48
#define NAND_LBN_LEN		BYTES(NAND_LBN_BITS)
#define NAND_CRC_OFF		(NAND_LBN_OFF + NAND_LBN_LEN)
#define NAND_CRC_BITS		16
#define NAND_CRC_LEN		BYTES(NAND_CRC_BITS)
#define NAND_TYPE_OFF		(NAND_CRC_OFF + NAND_CRC_LEN)
#define NAND_TYPE_BITS		8
#define NAND_TYPE_LEN		BYTES(NAND_TYPE_BITS)
#define NAND_ECC_OFF		(NAND_TYPE_OFF + NAND_TYPE_LEN)
#define NAND_ECC_BITS		52
#define NAND_ECC_LEN		BYTES(NAND_ECC_BITS)

#pragma pack(pop)

/* Reads a 512 byte page (even if the device page size is larger) */
static void nand_readSlotFromFlash(PhysicalStorage *pPS, void *pDataOut, size_t slotLength, Block block, Slot slotIndexInBlock)
{
    FlashOffset pagesize = PAGE_SIZE;
    FlashOffset dataoffset, spareoffset;
    FlashPage pageInBlock, slotIndexInPage;
    FlashIOVector vec[2];

    /* Expect nand pages to be a multiple of 512 bytes */
    WlfsAssert(pagesize % 512 == 0);

    /* Expect nand pages to have one byte of spare for every 32 bytes of main storage */
    WlfsAssert(pagesize == wlfs2_flash_spare_size(pPS->flash, block) * 32);

    WlfsAssert(slotLength == 528);

    /* Expect pages_per_flash_page to be a power of two */
    WlfsAssert((SLOTS_PER_PAGE & (SLOTS_PER_PAGE - 1)) == 0);

    pageInBlock     = slotIndexInBlock / SLOTS_PER_PAGE;
    slotIndexInPage = slotIndexInBlock & (SLOTS_PER_PAGE - 1);
    dataoffset      = (FlashOffset) slotIndexInPage * 512;

    /* Cache hit? serve from RAM */
    if (!(rc_valid && rc_block == block && rc_page == pageInBlock))
    {
        /* Cache miss: read whole page (data + spare) into the cache */
        vec[0].buf    = rc_data;
        vec[0].len    = PAGE_SIZE;
        vec[0].offset = 0;

        vec[1].buf    = rc_spare;
        vec[1].len    = SLOTS_PER_PAGE * 16;
        vec[1].offset = PAGE_SIZE;

        wlfs2_flash_readvec_paged(pPS->flash, block, pageInBlock, vec, 2);

        rc_block = block;
        rc_page  = pageInBlock;
        rc_valid = true;
    }

    /* Return requested 528 bytes from cached page */
    memcpy(pDataOut, rc_data + dataoffset, 512);
    memcpy((uint8_t *) pDataOut + 512, rc_spare + (slotIndexInPage * 16), 16);
}

/* Writes a 512 byte page (even if the device page size is larger). Returns
 * true on success. */
static fdbool nand_writeSlotToFlashPage(PhysicalStorage *pPS, void *buf, size_t len, Block block, Slot page)
{
    FlashOffset pagesize = wlfs2_flash_page_size(pPS->flash, block);
    int ret;

    /* Expect nand pages to be a multiple of 512 bytes */
    WlfsAssert(pagesize % 512 == 0);

    /* Expect nand pages to have one byte of spare for every 32 bytes of
       main storage */
    WlfsAssert(pagesize == wlfs2_flash_spare_size(pPS->flash, block) * 32);

    WlfsAssert(len == 528);

    if (pagesize == 512)
    {
        ret = wlfs2_flash_write_paged(pPS->flash, buf, len, block, page, 0);

        if (ret != 0)
            return false;
        else
            return true;
    }
    else
    {
        FlashOffset pages_per_flash_page = pagesize / 512;
        FlashOffset dataoffset, spareoffset;
        FlashPage flashpage, flashpageremainder;
        FlashIOVector vec[2];
        int count;

        /* Expect pages_per_flash_page to be a power of two */
        WlfsAssert((pages_per_flash_page & (pages_per_flash_page - 1)) == 0);

        flashpage          = page / pages_per_flash_page;
        flashpageremainder = page & (pages_per_flash_page - 1);
        dataoffset         = flashpageremainder * 512;
        spareoffset        = pages_per_flash_page * 512 + flashpageremainder * 16;

        vec[0].buf    = buf;
        vec[0].len    = sz_min(512, len);
        vec[0].offset = dataoffset;

        if (len <= 512)
            count = 1;
        else
        {
            vec[1].buf    = (uint8_t *) buf + 512;
            vec[1].len    = len - 512;
            vec[1].offset = spareoffset;
            count         = 2;
        }

        ret = wlfs2_flash_writevec_paged(pPS->flash, block, flashpage, vec, count);

        if (ret != 0)
            return false;
        else
            return true;
    }
}

static fdbool nand_checkbadblock(PhysicalStorage *pPS, Block block)
{
    return (0 != wlfs2_flash_block_is_bad(pPS->flash, block));
}

static fdbool nand_writeClusterHeader(PhysicalStorage *pPS, Cluster cluster, LogBlockCount spare_slots, Cluster spare_clusters, 
    size_t logblocksize, ClusterType type, ImageGeneration imagegen, uint64_t cycle_count, ClusterGeneration *pClusterGeneration)
{
    Block block;
    struct nand_flash_cluster_header_struct header      = { 0 };
    struct nand_flash_cluster_spare_struct header_spare = { 0 };
    SlotCacheEntry *pSlotEntry;
    uint8_t *buf;

    WlfsAssert(sizeof(header) == 512);

    pSlotEntry = common_alloc_pagebuf(pPS);
    WlfsAssert(pSlotEntry != NULL);
    buf = pSlotEntry->slotBuffer;

    clusterToBlock(pPS, cluster, 0, &block, NULL, NULL, NULL);

    header.magic            = FLASH_CLUSTER_MAGIC;
    header.version          = WLFS_VERSION;
    header.logblock_size    = logblocksize;
    header.cycle_count      = cycle_count;
    header.header_length    = sizeof(header);
    header.spare_slots      = spare_slots;
    header.spare_clusters   = spare_clusters;
    header.image_generation = imagegen;

    switch (type)
    {
        case ClusterTypeData:
            header.generation = pPS->next_data_generation++;
            break;

        case ClusterTypeDirectory:
            header.generation = pPS->next_dir_generation++;
            break;

        case ClusterTypeErased:
            header.generation = pPS->next_erased_generation++;
            break;

        default:
            WlfsAssert(false);
    }

    if (pClusterGeneration)
        *pClusterGeneration = header.generation;

    header.block_number   = block;
    header.total_blocks   = wlfs2_flash_num_blocks(pPS->flash);
    header.cluster_number = cluster;
    header.total_clusters = phys_clustercount(pPS);
    header.cluster_slots  = pPS->slots_per_cluster;
    header.type           = type;
    header.header_crc     = compute_crc_ccitt(&header, offsetof(struct nand_flash_cluster_header_struct, header_crc));
    header.header_ecc     = compute_bch_ecc(&header, 504);
    memcpy(buf, &header, sizeof(header));

    header_spare.reserved1 = header_spare.reserved2 = ~(uint64_t) 0;
    memcpy(buf + 512, &header_spare, sizeof(header_spare));

    /* Skip the block if it's known to be bad. */
    if (!bs_query(pPS->bbm, block))
    {
        if (nand_writeSlotToFlashPage(pPS, buf, 528, block, 0))
        {
            /* We successfully headered the cluster. Return a success value. */
            common_free_pagebuf(pPS, pSlotEntry);

            return true;
        }

        /* If a NAND flash write operation concludes with a failure status, we
         * have to call the block bad. Add it to the bad block map and return
         * failure.
         */
        bs_add(pPS->bbm, block);
        bs_add(pPS->bcm, cluster);
        pPS->last_new_bad_block = block;
    }

    common_free_pagebuf(pPS, pSlotEntry);

    /* We failed to at all write a header onto this cluster so we are
     * forced to return a failure value */
    return false;
}

static fdbool nand_readclusterheader(PhysicalStorage *pPS, Cluster cluster, LogBlockCount *spare_slots, Cluster *spare_clusters,
    size_t *logblocksize, uint64_t *cycle_count, ClusterType *type, ClusterGeneration *cg, ImageGeneration *ig, 
    fdbool *stale_cluster)
{
    Block block;
    SlotCacheEntry *pSlotEntry;
    uint8_t *buf;
    struct nand_flash_cluster_header_struct header      = { 0 };
    struct nand_flash_cluster_spare_struct header_spare = { 0 };
    uint64_t ecc;

    WlfsAssert(sizeof(header) == 512);

    clusterToBlock(pPS, cluster, 0, &block, NULL, NULL, NULL);

    /* Don't bother reading from bad blocks */
    if (bs_query(pPS->bbm, block))
        return false;

    pSlotEntry = common_alloc_pagebuf(pPS);
    WlfsAssert(pSlotEntry != NULL);
    buf = pSlotEntry->slotBuffer;

    nand_readSlotFromFlash(pPS, buf, 528, block, 0);

    memcpy(&header_spare, buf + 512, sizeof(header_spare));

    ecc = ((struct nand_flash_cluster_header_struct *) buf)->header_ecc;

    /* Read the ECC and check for/correct errors. If there are too many
     * errors then perhaps we didn't really find a header yet. */
    if (!decode_bch_ecc(buf, 504, ecc))
    {
        common_free_pagebuf(pPS, pSlotEntry);

        return false;
    }

    memcpy(&header, buf, sizeof(header));

    common_free_pagebuf(pPS, pSlotEntry);

    /* Check the CRC as well, for double safety */
    if (header.header_crc != compute_crc_ccitt(&header, offsetof(struct nand_flash_cluster_header_struct, header_crc)))
        return false;

    if (header.type != ClusterTypeDirectory && header.type != ClusterTypeData && header.type != ClusterTypeErased)
        return false;

    /* We now have a validated header. Extract the data and return success. */
    if (spare_slots)
        *spare_slots = header.spare_slots;

    if (spare_clusters)
        *spare_clusters = header.spare_clusters;

    if (logblocksize)
        *logblocksize = header.logblock_size;

    if (type)
        switch (header.type)
        {
            case ClusterTypeData:
                *type = ClusterTypeData;
                break;

            case ClusterTypeDirectory:
                *type = ClusterTypeDirectory;
                break;

            case ClusterTypeErased:
                *type = ClusterTypeErased;
                break;

            default:
                WlfsAssert(false); /* We already checked this condition */
        }

    if (cg)
        *cg = header.generation;

    if (ig)
        *ig = header.image_generation;

    if (cycle_count)
        *cycle_count = header.cycle_count;

    if (stale_cluster)
    {
        fdbool stale = false;

        if (header.block_number != block)
            stale = true;

        if (header.total_blocks != wlfs2_flash_num_blocks(pPS->flash))
            stale = true;

        if (header.cluster_number != cluster)
            stale = true;

        if (header.total_clusters != phys_clustercount(pPS))
            stale = true;

        if (header.cluster_slots != pPS->slots_per_cluster)
            stale = true;

        *stale_cluster = stale;
    }

    return true;
}

static LogBlockCount nand_blockslotcount(PhysicalStorage *pPS, Block block)
{
    /* Each slot is exactly 528 bytes. There is no extra overhead accounting
     * to worry about */
    return wlfs2_flash_block_size(pPS->flash, block) / 528;
}

static LogBlockType decode_log_block_type(unsigned int t)
{
    switch (t)
    {
        case 0:
            return LogBlockTypeDirectory;

        case 1:
            return LogBlockTypeData;

        case 2:
            return LogBlockTypeMetadata;

        case 0xFFu:
            return LogBlockTypeNotALogBlock;

        default:
            return LogBlockTypeInvalid;
    }
}

static unsigned int encode_log_block_type(LogBlockType t)
{
    switch (t)
    {
        case LogBlockTypeDirectory:
            return 0;

        case LogBlockTypeData:
            return 1;

        case LogBlockTypeMetadata:
            return 2;

        case LogBlockTypeNotALogBlock:
            return 0xFFu;

            /* We should never try to encode anything else */

        default:
            WlfsAssert(false);

            return ~0;
    }
}

static INLINE uint_fast64_t unpack_max64(const void *voidbuf, size_t bits)
{
    const uint8_t *buf = voidbuf;
    size_t len         = BYTES(bits);

    return (((len >= 1) ? ((uint_fast64_t) buf[0] << (8 * (len - 1))) : 0) | ((len >= 2) ? ((uint_fast64_t) buf[1] << (8 * (len - 2))) : 0) | ((len >= 3) ? ((uint_fast64_t) buf[2] << (8 * (len - 3))) : 0) | ((len >= 4) ? ((uint_fast64_t) buf[3] << (8 * (len - 4))) : 0) | ((len >= 5) ? ((uint_fast64_t) buf[4] << (8 * (len - 5))) : 0) | ((len >= 6) ? ((uint_fast64_t) buf[5] << (8 * (len - 6))) : 0) | ((len >= 7) ? ((uint_fast64_t) buf[6] << (8 * (len - 7))) : 0) | ((len >= 8) ? ((uint_fast64_t) buf[7] << (8 * (len - 8))) : 0)) & MASK64(bits);
}

static INLINE void pack_max64(void *voidbuf, size_t bits, uint_fast64_t value)
{
    uint8_t *buf = voidbuf;
    size_t len   = BYTES(bits);

    value &= MASK64(bits);

    if (len >= 1)
        buf[0] = (value >> (8 * (len - 1))) & 0xffu;

    if (len >= 2)
        buf[1] = (value >> (8 * (len - 2))) & 0xffu;

    if (len >= 3)
        buf[2] = (value >> (8 * (len - 3))) & 0xffu;

    if (len >= 4)
        buf[3] = (value >> (8 * (len - 4))) & 0xffu;

    if (len >= 5)
        buf[4] = (value >> (8 * (len - 5))) & 0xffu;

    if (len >= 6)
        buf[5] = (value >> (8 * (len - 6))) & 0xffu;

    if (len >= 7)
        buf[6] = (value >> (8 * (len - 7))) & 0xffu;

    if (len >= 8)
        buf[7] = (value >> (8 * (len - 8))) & 0xffu;
}

static fdbool nand_getSlotEntry(PhysicalStorage *pPS, Cluster cluster, Slot slot, SlotCacheEntry **pSlotEntry)
{
    SlotCacheEntry *pCacheEntry;
    Block block;
    Slot page;
    uint8_t *spare_bytes;
    uint_fast64_t ecc;
    uint_fast16_t crc;

    /* We essentially always copy for NAND, so alloc the buffer up-front */
    pCacheEntry = common_alloc_pagebuf(pPS);

    if (!pCacheEntry)
        return false;

    clusterToBlock(pPS, cluster, slot, &block, &page, NULL, NULL);

    nand_readSlotFromFlash(pPS, pCacheEntry->slotBuffer, VIEW_SIZE, block, page);

    spare_bytes = pCacheEntry->slotBuffer + 512;

    ecc = unpack_max64(spare_bytes + NAND_ECC_OFF, NAND_ECC_BITS);

    if (!decode_bch_ecc(pCacheEntry->slotBuffer, 512 + 9, ecc))
    {
        common_free_pagebuf(pPS, pCacheEntry);

        return false;
    }

    crc = (uint16_t) unpack_max64(spare_bytes + NAND_CRC_OFF, NAND_CRC_BITS);

    if (crc != update_crc_ccitt(compute_crc_ccitt(pCacheEntry->slotBuffer, 512 + 6), spare_bytes + NAND_TYPE_OFF, NAND_TYPE_LEN))
    {
        common_free_pagebuf(pPS, pCacheEntry);

        return false;
    }

    pCacheEntry->lbn    = (LBN) unpack_max64(spare_bytes + NAND_LBN_OFF, NAND_LBN_BITS);
    pCacheEntry->type   = decode_log_block_type(unpack_max64(spare_bytes + NAND_TYPE_OFF, NAND_TYPE_BITS));
    pCacheEntry->addr.c = cluster;
    pCacheEntry->addr.s = slot;

    *pSlotEntry = pCacheEntry;

    return true;
}

static fdbool nand_releaseSlotEntry(PhysicalStorage *pPS, Cluster cluster, Slot slot, SlotCacheEntry *pSlotEntry)
{
    common_free_pagebuf(pPS, pSlotEntry);

    return true;
}

static void nand_buildWriteSlotBuffer(PhysicalStorage *pPS, Cluster cluster, Slot slot, const void *data, LBN lbn, LogBlockType type, uint8_t *buf)
{
    uint8_t *spare_bytes;

    memcpy(buf, data, 512);

    WlfsAssert((type == LogBlockTypeNotALogBlock && lbn == ~0ull) || ((lbn & 0xffff000000000000ull) == 0ull));

    spare_bytes = (uint8_t *) (buf + 512);
    pack_max64(spare_bytes + NAND_LBN_OFF, NAND_LBN_BITS, lbn & 0x0000ffffffffffffull);
    pack_max64(spare_bytes + NAND_TYPE_OFF, NAND_TYPE_BITS, encode_log_block_type(type));
    pack_max64(spare_bytes + NAND_CRC_OFF, NAND_CRC_BITS, update_crc_ccitt(compute_crc_ccitt(buf, 512 + 6), spare_bytes + NAND_TYPE_OFF, 1));
    pack_max64(spare_bytes + NAND_ECC_OFF, NAND_ECC_BITS, compute_bch_ecc(buf, 512 + 9));
}

static fdbool nand_writeslot(PhysicalStorage *pPS, Cluster cluster, Slot slot, const void *data, LBN lbn, LogBlockType type)
{
    SlotCacheEntry *pSlotEntry;
    uint8_t *buf;
    fdbool ret;
    Block block;
    Slot page;

    /* We need to compute ECC, so allocate a buffer to work on the data in. */
    pSlotEntry = common_alloc_pagebuf(pPS);

    if (!pSlotEntry)
        return false;

    buf = pSlotEntry->slotBuffer;

    nand_buildWriteSlotBuffer(pPS, cluster, slot, data, lbn, type, buf);

    clusterToBlock(pPS, cluster, slot, &block, &page, NULL, NULL);
    ret = nand_writeSlotToFlashPage(pPS, buf, 528, block, page);

    if (!ret)
    {
        /* Write failed. Update the BBM and the BCM */
        bs_add(pPS->bbm, block);
        bs_add(pPS->bcm, cluster);
        pPS->last_new_bad_block = block;
    }

    common_free_pagebuf(pPS, pSlotEntry);

    return ret;
}

static fdbool nand_writeSlot_delayed(PhysicalStorage *pPS, Cluster clusterId, Slot slot, const void *pData, LBN lbn, LogBlockType logBlockType)
{
    SlotCacheEntry *pSlotEntry;
    uint8_t *buf;
    fdbool ret = true;
    Block block;
    Slot pSlotNumber;
    FlashPage flashpage;
    FlashOffset flashoffset;

    /* We need to compute ECC, so allocate a buffer to work on the data in. */
    pSlotEntry = common_alloc_pagebuf(pPS);

    if (!pSlotEntry)
        return false;

    buf = pSlotEntry->slotBuffer;

    nand_buildWriteSlotBuffer(pPS, clusterId, slot, pData, lbn, logBlockType, buf);

    clusterToBlock(pPS, clusterId, slot, &block, &pSlotNumber, &flashpage, &flashoffset);

    if (pPS->pendingCount && (pPS->pendingPhysicalBlock != block || pPS->pendingPage != flashpage))
    {
        /* Changing to a different flashblock. Flush the cache. */
        ret = phys_flush_delayed_writes(pPS);
    }

    /* We must now either have an empty cache or a cache entry corresponding to
     * the flashpage we are writing */
    WlfsAssert(!pPS->pendingCount || (pPS->pendingPhysicalBlock == block && pPS->pendingPage == flashpage));

    pPS->pendingPhysicalBlock                   = block;
    pPS->pendingPage                    = flashpage;
    pPS->slotIndexInPage_delayed[pPS->pendingCount] = pSlotNumber;
    pPS->slotEntry_delayed[pPS->pendingCount]      = pSlotEntry;

    if (++pPS->pendingCount == MAX_DELAYED_WRITES)
        ret = phys_flush_delayed_writes(pPS) && ret;

    WlfsAssert(pPS->pendingCount < MAX_DELAYED_WRITES);

    return ret;
}

static fdbool nand_flush_delayed_writes(PhysicalStorage *pPS)
{
    int i;
    fdbool ret = true;
    FlashIOVector vec[2 * MAX_DELAYED_WRITES];
    FlashOffset pages_per_flash_page;

    /* Don't do anything when there's nothing to flush */
    if (pPS->pendingCount == 0)
        return true;

    pages_per_flash_page = wlfs2_flash_page_size(pPS->flash, pPS->pendingPhysicalBlock) / 512;
    WlfsAssert(POWER_OF_TWO(pages_per_flash_page));

    /* Build up an I/O vector representing all of the partial pages in the
     * page in ascending column address order (first main data area then spare * area). */
    for (i = 0; i < pPS->pendingCount; i++)
    {
        FlashPage flashpageremainder;

        flashpageremainder = pPS->slotIndexInPage_delayed[i] & (pages_per_flash_page - 1);

        vec[i].buf    = pPS->slotEntry_delayed[i]->slotBuffer;
        vec[i].len    = 512;
        vec[i].offset = flashpageremainder * 512;

        vec[i + pPS->pendingCount].buf    = pPS->slotEntry_delayed[i]->slotBuffer + 512;
        vec[i + pPS->pendingCount].len    = 16;
        vec[i + pPS->pendingCount].offset = pages_per_flash_page * 512 + flashpageremainder * 16;
    }

    /* Write the whole I/O vector */
    ret = !(wlfs2_flash_writevec_paged(pPS->flash, pPS->pendingPhysicalBlock, pPS->pendingPage, vec, 2 * pPS->pendingCount));

    /* Even if one or more writes failed, free all the buffers. Recovery and
     * rewrites have to happen at a higher level. */
    for (i = 0; i < pPS->pendingCount; i++)
    {
        common_free_pagebuf(pPS, pPS->slotEntry_delayed[i]);
        pPS->slotIndexInPage_delayed[i] = 0;
        pPS->slotEntry_delayed[i]      = 0;
    }

    pPS->pendingPhysicalBlock = 0xdeadbeef;
    pPS->pendingPage  = 0xdeadbeef;
    pPS->pendingCount        = 0;

    return ret;
}

static fdbool nand_isSlotErased(PhysicalStorage *pPS, Cluster cluster, Slot slot)
{
    SlotCacheEntry *pSlotEntry;
    unsigned char *buf;
    Block block;
    Slot page;
    int i;
    fdbool ret = true;

    pSlotEntry = common_alloc_pagebuf(pPS);
    WlfsAssert(pSlotEntry != NULL); /* We just can't cope if we can't alloc this
                               * buffer */
    buf = pSlotEntry->slotBuffer;

    clusterToBlock(pPS, cluster, slot, &block, &page, NULL, NULL);
    nand_readSlotFromFlash(pPS, buf, 528, block, page);

    for (i = 0; ret && i < 528; i++)
        if (buf[i] != 0xff)
            ret = false;

    common_free_pagebuf(pPS, pSlotEntry);

    return ret;
}

static const struct PhysicalStorageOpStruct nand_opv = {
    nand_checkbadblock,
    nand_writeClusterHeader,
    nand_readclusterheader,
    nand_blockslotcount,
    nand_getSlotEntry,
    nand_releaseSlotEntry,
    nand_writeslot,
    nand_writeSlot_delayed,
    nand_flush_delayed_writes,
    nand_isSlotErased,
};

/* WLFSv2 physical storage layer NOR-specific routines */

static LogBlockCount nor_blockslotcount(PhysicalStorage *pPS, Block block)
{
    /* Each slot is exactly 528 bytes. There is no extra overhead accounting
     * to worry about */
    return wlfs2_flash_block_size(pPS->flash, block) / 528;
}

static const struct PhysicalStorageOpStruct nor_opv = {
    NULL, /* checkbadblock */
    NULL,
    NULL, /* readclusterheader */
    nor_blockslotcount,
    NULL, /* acquireslotview */
    NULL, /* releaseslotview */
    NULL, /* writeslot */
    NULL, /* writeslot_delayed */
    NULL, /* flush_delayed_writes */
    NULL, /* slotiserased */
};

/* WLFSv2 physical storage layer private routines */

static fdbool phys_checkbadblock(PhysicalStorage *pPS, Block block)
{
    if (bs_query(pPS->bbm, block))
        return true;

    /* Call the technology-appropriate bad block check here */

    if (pPS->opv.checkbadblock)
        return pPS->opv.checkbadblock(pPS, block);

    return false;
}

static INLINE LogBlockCount phys_blockslotcount(PhysicalStorage *pPS, Block block)
{
    return pPS->opv.blockslotcount(pPS, block);
}

static FlashPage gcd(FlashPage a, FlashPage b)
{
    unsigned int sh;

    /* Binary GCD algorithm */
    if (a == 0)
        return b;

    sh = ffsul(a | b) - 1;
    a >>= sh;
    b >>= sh;

    do
    {
        if ((a & 1) == 0)
            a >>= 1;
        else if ((b & 1) == 0)
            b >>= 1;
        else if (a >= b)
            a = (a - b) >> 1;
        else
            b = (b - a) >> 1;

    }

    while (a > 0);

    return b << sh;
}

static INLINE FlashPage lcm(FlashPage a, FlashPage b)
{
    return (a / gcd(a, b)) * b;
}

/* WLFSv2 physical storage layer public interface routines */

extern PhysicalStorage *phys_makephys(FlashDevice *pFlash, LogBlockCount min_cluster_slots, BlockSet bbm, BlockSet blockSet)
{
    PhysicalStorage *pPS;
    Block i;
    uint_least32_t slots_per_cluster;

    pPS = wlfs_pool_alloc(&phys_pool);

    if (!pPS)
        return NULL;

    /* read cache init */
    rc_valid = false;
    rc_block = 0;
    rc_page  = 0;

    pPS->flash                = pFlash;
    pPS->bbm                  = bbm;
    pPS->bcm                  = blockSet;
    pPS->last_new_bad_block   = 0xdeadbeef;
    pPS->next_data_generation = 0; /* Read these from flash when we know we're
                                    * formatted. */
    pPS->next_dir_generation    = 0;
    pPS->next_erased_generation = 0;

    pPS->pendingCount = 0;

    if (!wlfs_pool_init(&pPS->slotview_pool, "PhysicalStorageViews", sizeof(SlotCacheEntry), WLFS_MAXIMUM_ALIGNMENT, MAX_VIEWS, false, false))
    {
        wlfs_pool_free(&phys_pool, pPS);

        return NULL;
    }

    if (wlfs2_flash_is_paged(pFlash))
        pPS->opv = nand_opv;
    else
        pPS->opv = nor_opv;

    WlfsAssert(pPS->opv.writeclusterheader);
    WlfsAssert(pPS->opv.readclusterheader);
    WlfsAssert(pPS->opv.blockslotcount);
    WlfsAssert(pPS->opv.acquireslotview);
    WlfsAssert(pPS->opv.releaseslotview);
    WlfsAssert(pPS->opv.writeslot);
    WlfsAssert(pPS->opv.slotiserased);
    WlfsAssert(pPS->opv.flush_delayed_writes || !pPS->opv.writeslot_delayed);

    /* Discover the flash geometry and determine cluster sizes */
    pPS->num_blockruns            = 1;
    pPS->blockruns[0].first_block = 0;
    pPS->blockruns[0].num_blocks  = 1;
    pPS->blockruns[0].block_size  = wlfs2_flash_block_size(pPS->flash, 0);
    pPS->blockruns[0].block_pages = phys_blockslotcount(pPS, 0);

    for (i = 1; i < wlfs2_flash_num_blocks(pPS->flash); i++)
    {
        FlashOffset sz = wlfs2_flash_block_size(pPS->flash, i);

        if (sz == pPS->blockruns[pPS->num_blockruns - 1].block_size)
            pPS->blockruns[pPS->num_blockruns - 1].num_blocks++;
        else
        {
            if (pPS->num_blockruns == WLFS_PHYS_MAX_BLOCK_RUNS)
            {
                wlfs_printf("ERROR: Flash geometry too complex. Please increase WLFS_PHYS_MAX_BLOCK_RUNS\n");
                wlfs_pool_free(&phys_pool, pPS);

                return NULL;
            }

            pPS->blockruns[pPS->num_blockruns].first_block = i;
            pPS->blockruns[pPS->num_blockruns].num_blocks  = 1;
            pPS->blockruns[pPS->num_blockruns].block_size  = sz;
            pPS->blockruns[pPS->num_blockruns].block_pages = phys_blockslotcount(pPS, i);
            pPS->num_blockruns++;
        }
    }

    slots_per_cluster = 1;

    for (i = 0; i < pPS->num_blockruns; i++)
        slots_per_cluster = lcm(slots_per_cluster, pPS->blockruns[i].block_pages);

    for (i = 1; (i * slots_per_cluster) - 1 < min_cluster_slots; i++)
        ;

    slots_per_cluster *= i;

    /* Ensure that we've not overflowed */
    WlfsAssert(slots_per_cluster - 1 < (1u << 16));
    pPS->slots_per_cluster = slots_per_cluster;

    /* Now that we know how many slots go in a cluster, compute the cluster
     * boundary info in the blockruns array */
    for (i = 0; i < pPS->num_blockruns; i++)
    {
        struct flash_block_info_struct *run = &pPS->blockruns[i];
        Block blocks_per_cluster            = pPS->slots_per_cluster / run->block_pages;

        if (i == 0)
            run->first_cluster = 0;
        else
            run->first_cluster = pPS->blockruns[i - 1].first_cluster + pPS->blockruns[i - 1].num_clusters;

        /* Divide, rounding down. This doesn't try to pack blocks of different
         * sizes into a cluster, so may waste blocks in funny geometries. */
        run->num_clusters       = run->num_blocks / blocks_per_cluster;
        run->blocks_per_cluster = blocks_per_cluster;
    }

    pPS->cache_head = pPS->cache_tail = NULL;
    InitializeSplayTree(&PhysViewSplayDriver, &pPS->cache_splay);

    return pPS;
}

extern void phys_freephys(PhysicalStorage *pPS)
{
    phys_flush_delayed_writes(pPS);

    /* Empty the pSlotEntry cache */
    while (pPS->cache_head)
    {
        SlotCacheEntry *pSlotEntry;

        pSlotEntry             = pPS->cache_head;
        pPS->cache_head = pSlotEntry->lru_next;

        wlfs_pool_free(&pPS->slotview_pool, pSlotEntry);
    }

    wlfs_pool_destroy(&pPS->slotview_pool);
    wlfs_pool_free(&phys_pool, pPS);
}

extern void phys_setgenerations(PhysicalStorage *pPS, ClusterGeneration next_data_gen, ClusterGeneration next_dir_gen, ClusterGeneration next_erased_gen)
{
    WlfsAssert(pPS->next_data_generation == 0);
    WlfsAssert(pPS->next_dir_generation == 0);
    WlfsAssert(pPS->next_erased_generation == 0);

    pPS->next_data_generation   = next_data_gen;
    pPS->next_dir_generation    = next_dir_gen;
    pPS->next_erased_generation = next_erased_gen;
}

ssize_t phys_getSlotEntry(PhysicalStorage *pPS, Cluster cluster, Slot slot, const void **ppSlotBuffer, LBN *viewmeta, LogBlockType *pSlotType, const void **view_cookie)
{
    fdbool ret;
    SlotCacheEntry *pSlotEntry;

    WlfsAssert(pPS->opv.acquireslotview);

    if ((pSlotEntry = slotCache_find(pPS, cluster, slot)) != NULL)
    {
        /* Ensure that this pSlotEntry can't be stolen from the cache and recycled
         * while it's out with a client. We'll put it back in
         * phys_releaseslotview() if appropriate. */

        slotCache_remove(pPS, pSlotEntry);
    }
    else
    {
        ret = pPS->opv.acquireslotview(pPS, cluster, slot, &pSlotEntry);

        if (!ret)
            return -1;
    }

    *ppSlotBuffer = pSlotEntry->slotBuffer;
    *viewmeta    = pSlotEntry->lbn;
    *pSlotType    = pSlotEntry->type;
    *view_cookie = pSlotEntry;

    return 512;
}

ssize_t phys_releaseSlotEntry(PhysicalStorage *pPS, Cluster cluster, Slot slot, const void *viewpayload, LBN viewmeta,
    LogBlockType viewtype, const void *view_cookie, fdbool cache_it)
{
    SlotCacheEntry *pSlotEntry = (SlotCacheEntry *) view_cookie;
    fdbool ret     = true;

    WlfsAssert(pPS->opv.releaseslotview);
    WlfsAssert(viewmeta == pSlotEntry->lbn);
    WlfsAssert(viewtype == pSlotEntry->type);
    WlfsAssert(viewpayload == pSlotEntry->slotBuffer);

    if (cache_it)
        slotCache_insert(pPS, pSlotEntry);
    else
        ret = pPS->opv.releaseslotview(pPS, cluster, slot, pSlotEntry);

    return ret ? 512 : -1;
}

Cluster phys_clustercount(const PhysicalStorage *pPS)
{
    size_t i;
    Cluster ret = 0;

    for (i = 0; i < pPS->num_blockruns; i++)
        ret += pPS->blockruns[i].num_clusters;

    return ret;
}

LogBlockCount phys_totalslotcount(const PhysicalStorage *pPS)
{
    Cluster num_clusters = phys_clustercount(pPS);

    /* All clusters are the same size */
    return num_clusters * phys_clusterslotcount(pPS);
}

fdbool phys_slotiserased(PhysicalStorage *pPS, Cluster cluster, Slot slot)
{
    WlfsAssert(pPS->opv.slotiserased);

    return pPS->opv.slotiserased(pPS, cluster, slot);
}

fdbool phys_goodslot(PhysicalStorage *pPS, Cluster cluster, Slot slot)
{
    Block b;
    Slot p;

    clusterToBlock(pPS, cluster, slot, &b, &p, NULL, NULL);

    return (!bs_query(pPS->bbm, b));
}

Slot phys_clusterslotcount(const PhysicalStorage *pPS)
{
    return pPS->slots_per_cluster - 1;
}

void phys_performbadblockscan(PhysicalStorage *pPS)
{
    Block block, num_blocks;

    num_blocks = wlfs2_flash_num_blocks(pPS->flash);

    /* Make sure the bad block map contains all the bad blocks */
    for (block = 0; block < num_blocks; block++)
    {
        if (phys_checkbadblock(pPS, block))
        {
            Cluster cluster;

            bs_add(pPS->bbm, block);

            /* Translate to a cluster so we can add to the bcm as well */
            if (phys_clusterforblock(pPS, block, &cluster))
                bs_add(pPS->bcm, cluster);

            pPS->last_new_bad_block = block;
        }
    }
}

fdbool phys_clusterforblock(PhysicalStorage *pPS, Block block, Cluster *cluster)
{
    const struct flash_block_info_struct *run;
    Cluster ret;

    run = phys_blockflashblockinfo(pPS, block);
    WlfsAssert(run != NULL);

    ret = (block - run->first_block) / run->blocks_per_cluster;

    if (ret >= run->num_clusters)
    {
        /* There is no cluster for this block */
        return false;
    }
    else
    {
        *cluster = ret;

        return true;
    }
}

LogBlockCount phys_formatcluster(PhysicalStorage *pPS, Cluster cluster, LogBlockCount spare_slots, Cluster spare_clusters, 
    size_t logblocksize, ClusterType type, ImageGeneration imagegen, ClusterGeneration *newgen)
{
    Block block;
    fdbool bad = false;
    uint64_t cycle_count;
    const struct flash_block_info_struct *run;

    if (pPS->opv.readclusterheader(pPS, cluster, NULL, NULL, NULL, &cycle_count, NULL, NULL, NULL, NULL))
        cycle_count = cycle_count + 1;
    else
        cycle_count = 0;

    slotviewcache_invalidate_cluster(pPS, cluster);

    run = phys_clusterFlashBlockInfo(pPS, cluster);

    /* Erase all the good cluster blocks and mark all the bad cluster blocks */
    for (block = 0; block < run->blocks_per_cluster; block++)
    {
        Block which = (cluster - run->first_cluster) * run->blocks_per_cluster + block + run->first_block;

        WlfsAssert(which < wlfs2_flash_num_blocks(pPS->flash));

        if (bs_query(pPS->bbm, which))
        {
            bad = true;
            break;
        }

        if (wlfs2_flash_eraseblock(pPS->flash, which) != 0)
        {
            bs_add(pPS->bbm, which);
            bs_add(pPS->bcm, cluster);
            pPS->last_new_bad_block = which;
            bad                      = true;
            break;
        }
    }

    if (!bad)
    {
        /* Write the header in */
        if (!pPS->opv.writeclusterheader(pPS, cluster, spare_slots, spare_clusters, logblocksize, type, imagegen, cycle_count, newgen))
            return 0;

        return phys_clusterslotcount(pPS);
    }
    else
        return 0;
}

fdbool phys_readclusterheader(PhysicalStorage *pPS, Cluster cluster, LogBlockCount *spare_slots, Cluster *spare_clusters, size_t *logblocksize, ClusterType *type, ClusterGeneration *cg, ImageGeneration *ig, fdbool *stale_cluster)
{
    WlfsAssert(pPS->opv.readclusterheader);

    return pPS->opv.readclusterheader(pPS, cluster, spare_slots, spare_clusters, logblocksize, NULL, type, cg, ig, stale_cluster);
}

static INLINE fdbool mem_filled_with_byte(const void *buf, uint8_t byte, size_t size)
{
    const u_int8_t *bbuf = (const u_int8_t *) buf;

    while (size--)
    {
        if (*bbuf++ != byte)
            return false;
    }

    return true;
}

fdbool phys_getSlotInfo(PhysicalStorage *pPS, Cluster cluster, Slot slot, LBN *pBlockNumber, LogBlockType *pType, fdbool *pAllZero)
{
    /* This is just a wrapper which attempts to acquire a pSlotEntry of the slot.
     * We can't really do significantly less work since we need to decode the
     * ECC in memory before we can check the CRC. */
    fdbool ret;
    SlotCacheEntry *pSlotEntry;

    ret = pPS->opv.acquireslotview(pPS, cluster, slot, &pSlotEntry);

    if (!ret)
        return false;

    if (pAllZero)
        *pAllZero = mem_filled_with_byte(pSlotEntry->slotBuffer, 0, 512);

    if (pBlockNumber)
        *pBlockNumber = pSlotEntry->lbn;

    if (pType)
        *pType = pSlotEntry->type;

    pPS->opv.releaseslotview(pPS, cluster, slot, pSlotEntry);

    return true;
}

fdbool phys_writeslot(PhysicalStorage *pPS, Cluster cluster, Slot slot, const void *data, LBN blocknum, LogBlockType type)
{
    WlfsAssert(pPS->opv.writeslot);
    WlfsAssert(slot < phys_clusterslotcount(pPS));

    return pPS->opv.writeslot(pPS, cluster, slot, data, blocknum, type);
}

fdbool phys_writeslot_delayed(PhysicalStorage *pPS, Cluster cluster, Slot slot, const void *data, LBN blocknum, LogBlockType type)
{
    if (!pPS->opv.writeslot_delayed)
        return phys_writeslot(pPS, cluster, slot, data, blocknum, type);
    else
    {
        WlfsAssert(pPS->opv.flush_delayed_writes);

        return pPS->opv.writeslot_delayed(pPS, cluster, slot, data, blocknum, type);
    }
}

fdbool phys_flush_delayed_writes(PhysicalStorage *pPS)
{
    if (!pPS->opv.flush_delayed_writes)
        return true;
    else
    {
        WlfsAssert(pPS->opv.flush_delayed_writes);

        return pPS->opv.flush_delayed_writes(pPS);
    }
}

Block phys_lastnewbadblock(PhysicalStorage *pPS)
{
    return pPS->last_new_bad_block;
}


