/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Multiplicative (Fibonacci) hashing of integers and pointers, written for
 * nfs-fuse.  The multiplier is 2^N divided by the golden ratio, rounded to an
 * odd number; the top bits of the product are the best mixed, so they are
 * the ones used.
 */

#ifndef _HSFS_HASH_H
#define _HSFS_HASH_H

#include <hsfs/types.h>
#include <hsfs/log2.h>

#define HSFS_HASH_MUL32 0x9e3779b9U
#define HSFS_HASH_MUL64 0x9e3779b97f4a7c15ULL

static inline u32 hash_32(u32 val, unsigned int bits)
{
	if (bits == 0)
		return 0;
	return (u32)(val * HSFS_HASH_MUL32) >> (32 - bits);
}

static inline u32 hash_64(u64 val, unsigned int bits)
{
	if (bits == 0)
		return 0;
	return (u32)((val * HSFS_HASH_MUL64) >> (64 - bits));
}

#if BITS_PER_LONG == 32
#define hash_long(val, bits) hash_32((u32)(val), bits)
#else
#define hash_long(val, bits) hash_64((u64)(val), bits)
#endif

static inline unsigned long hash_ptr(const void *ptr, unsigned int bits)
{
	return hash_long((unsigned long)ptr, bits);
}

#endif /* _HSFS_HASH_H */
