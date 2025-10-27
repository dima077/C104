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

#ifndef I_WLFS2_ECC_H_
#define I_WLFS2_ECC_H_

#include <stdint.h>
#include <stdlib.h>

#include "wlfs-types.h"

extern void	wlfs_ecc_init(void);
extern uint16_t compute_crc_ccitt(const void *buf, size_t len);
extern uint16_t update_crc_ccitt(uint16_t crc_in, const void *buf, size_t len);
extern uint64_t compute_bch_ecc(const void *buf, size_t len);
extern fdbool	decode_bch_ecc(void *buf, size_t len, uint64_t ecc);
extern fdbool	check_bch_ecc(const void *buf, size_t len, uint64_t ecc);

extern fdbool	wlfs_ecc_test(int vigor);

#endif /* I_WLFS2_ECC_H_ */
