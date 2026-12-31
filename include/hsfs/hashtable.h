/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Fixed size hash tables: an array of hlist_head whose size is a power of
 * two.  Written for nfs-fuse.
 */

#ifndef _HSFS_HASHTABLE_H
#define _HSFS_HASHTABLE_H

#include <hsfs/types.h>
#include <hsfs/list.h>
#include <hsfs/hash.h>

#ifndef ARRAY_SIZE
# define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#endif

/* name is a real array, not a pointer: its size is found at compile time */
#define DECLARE_HASHTABLE(name, bits) struct hlist_head name[1 << (bits)]

#define HASH_SIZE(name) (ARRAY_SIZE(name))
#define HASH_BITS(name) ilog2(HASH_SIZE(name))

/* 32 bit keys use the cheaper 32 bit hash */
#define hash_min(val, bits) \
	(sizeof(val) <= 4 ? hash_32((u32)(val), bits) : hash_long(val, bits))

static inline void hash_init_(struct hlist_head *ht, unsigned int size)
{
	unsigned int i;

	for (i = 0; i < size; i++)
		INIT_HLIST_HEAD(&ht[i]);
}

#define hash_init(table) hash_init_(table, HASH_SIZE(table))

#define hash_add(table, node, key) \
	hlist_add_head(node, &(table)[hash_min(key, HASH_BITS(table))])

static inline int hash_hashed(const struct hlist_node *node)
{
	return !hlist_unhashed(node);
}

static inline void hash_del(struct hlist_node *node)
{
	hlist_del_init(node);
}

/* all objects of the table; bkt is the bucket counter */
#define hash_for_each(table, bkt, node, obj, member)				\
	for ((bkt) = 0, (node) = NULL;						\
	     (node) == NULL && (bkt) < HASH_SIZE(table); (bkt)++)		\
		hlist_for_each_entry(obj, node, &(table)[bkt], member)

#define hash_for_each_safe(table, bkt, node, tmp, obj, member)			\
	for ((bkt) = 0, (node) = NULL;						\
	     (node) == NULL && (bkt) < HASH_SIZE(table); (bkt)++)		\
		hlist_for_each_entry_safe(obj, node, tmp, &(table)[bkt], member)

/* the objects in the bucket that key hashes to (they may differ in key) */
#define hash_for_each_possible(table, obj, node, member, key)			\
	hlist_for_each_entry(obj, node,						\
		&(table)[hash_min(key, HASH_BITS(table))], member)

#define hash_for_each_possible_safe(table, obj, node, tmp, member, key)		\
	hlist_for_each_entry_safe(obj, node, tmp,				\
		&(table)[hash_min(key, HASH_BITS(table))], member)

#endif /* _HSFS_HASHTABLE_H */
