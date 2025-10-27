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

#ifndef I_WLFS_TYPES_H_
#define I_WLFS_TYPES_H_

#include <stdint.h>
#include "wlfs-port.h"

typedef enum {
    ClusterTypeData,
    ClusterTypeDirectory,
    ClusterTypeErased
} ClusterType;

typedef enum {
    LogBlockTypeData,
    LogBlockTypeMetadata,
    LogBlockTypeDirectory,
    LogBlockTypeNotALogBlock,
    LogBlockTypeInvalid
} LogBlockType;

#if defined(LARGE_FLASH)
typedef uint_least64_t	Cluster;
typedef uint_least64_t	Block;
typedef uint_least64_t	LogBlockCount;
typedef uint_least64_t	ClusterGeneration;
#else
typedef uint_least32_t	Cluster;
typedef uint_least32_t	Block;
typedef uint_least32_t	LogBlockCount;
typedef uint_least32_t	ClusterGeneration;
#endif
typedef uint_least64_t	ImageGeneration;
typedef uint_least16_t	Slot;

#endif /* I_WLFS_TYPES_H_ */
