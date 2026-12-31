/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Integer base 2 logarithm, written for nfs-fuse.
 */

#ifndef _HSFS_LOG2_H
#define _HSFS_LOG2_H

#include <hsfs/types.h>

/* floor(log2(n)) at run time; n must not be 0 */
static inline unsigned int ilog2_u64(unsigned long long n)
{
	unsigned int r = 0;

	while (n >>= 1)
		r++;
	return r;
}

/*
 * ilog2(n): floor(log2(n)).  A constant expression when n is one, so that it
 * can be used to size arrays and in static initialisers.
 */
#define ILOG2_1_(n) ((n) >= 2ULL ? 1 : 0)
#define ILOG2_2_(n) ((n) >= (1ULL << 2) ? 2 + ILOG2_1_((n) >> 2) : ILOG2_1_(n))
#define ILOG2_4_(n) ((n) >= (1ULL << 4) ? 4 + ILOG2_2_((n) >> 4) : ILOG2_2_(n))
#define ILOG2_8_(n) ((n) >= (1ULL << 8) ? 8 + ILOG2_4_((n) >> 8) : ILOG2_4_(n))
#define ILOG2_16_(n) ((n) >= (1ULL << 16) ? 16 + ILOG2_8_((n) >> 16) : ILOG2_8_(n))
#define ilog2(n)								\
	((unsigned long long)(n) >= (1ULL << 32) ?				\
		32 + ILOG2_16_((unsigned long long)(n) >> 32) :			\
		ILOG2_16_((unsigned long long)(n)))

#endif /* _HSFS_LOG2_H */
