/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Doubly linked lists and hash lists, written for nfs-fuse.
 *
 * The names follow the common list idiom (struct list_head, struct
 * hlist_head, ...), so that the code reads the way most C programmers expect;
 * the implementation is not taken from any other project.
 */

#ifndef _HSFS_LIST_H
#define _HSFS_LIST_H

#include <stddef.h>

#ifndef container_of
#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))
#endif

/* ---- circular doubly linked list ---- */

struct list_head {
	struct list_head *next, *prev;
};

#define LIST_HEAD_INIT(name) { &(name), &(name) }
#define LIST_HEAD(name) struct list_head name = LIST_HEAD_INIT(name)

static inline void INIT_LIST_HEAD(struct list_head *list)
{
	list->next = list;
	list->prev = list;
}

static inline void list_link_(struct list_head *entry,
			      struct list_head *prev, struct list_head *next)
{
	next->prev = entry;
	entry->next = next;
	entry->prev = prev;
	prev->next = entry;
}

static inline void list_unlink_(struct list_head *prev, struct list_head *next)
{
	next->prev = prev;
	prev->next = next;
}

/* insert after head: the new entry becomes the first one */
static inline void list_add(struct list_head *entry, struct list_head *head)
{
	list_link_(entry, head, head->next);
}

/* insert before head: the new entry becomes the last one */
static inline void list_add_tail(struct list_head *entry, struct list_head *head)
{
	list_link_(entry, head->prev, head);
}

static inline void list_del(struct list_head *entry)
{
	list_unlink_(entry->prev, entry->next);
	entry->next = NULL;
	entry->prev = NULL;
}

static inline void list_del_init(struct list_head *entry)
{
	list_unlink_(entry->prev, entry->next);
	INIT_LIST_HEAD(entry);
}

static inline void list_move(struct list_head *entry, struct list_head *head)
{
	list_unlink_(entry->prev, entry->next);
	list_add(entry, head);
}

static inline void list_move_tail(struct list_head *entry, struct list_head *head)
{
	list_unlink_(entry->prev, entry->next);
	list_add_tail(entry, head);
}

static inline int list_empty(const struct list_head *head)
{
	return head->next == head;
}

#define list_entry(ptr, type, member) container_of(ptr, type, member)

#define list_for_each(pos, head) \
	for ((pos) = (head)->next; (pos) != (head); (pos) = (pos)->next)

#define list_for_each_entry(pos, head, member)					\
	for ((pos) = list_entry((head)->next, __typeof__(*(pos)), member);	\
	     &(pos)->member != (head);						\
	     (pos) = list_entry((pos)->member.next, __typeof__(*(pos)), member))

/* safe against removal of pos: tmp keeps the next entry */
#define list_for_each_entry_safe(pos, tmp, head, member)			\
	for ((pos) = list_entry((head)->next, __typeof__(*(pos)), member),	\
	     (tmp) = list_entry((pos)->member.next, __typeof__(*(pos)), member);\
	     &(pos)->member != (head);						\
	     (pos) = (tmp),							\
	     (tmp) = list_entry((tmp)->member.next, __typeof__(*(tmp)), member))

/* ---- hash list: a singly headed list for hash buckets ---- */

struct hlist_node {
	struct hlist_node *next, **pprev;
};

struct hlist_head {
	struct hlist_node *first;
};

#define HLIST_HEAD_INIT { NULL }

static inline void INIT_HLIST_HEAD(struct hlist_head *head)
{
	head->first = NULL;
}

static inline void INIT_HLIST_NODE(struct hlist_node *node)
{
	node->next = NULL;
	node->pprev = NULL;
}

static inline int hlist_unhashed(const struct hlist_node *node)
{
	return node->pprev == NULL;
}

static inline int hlist_empty(const struct hlist_head *head)
{
	return head->first == NULL;
}

static inline void hlist_add_head(struct hlist_node *node, struct hlist_head *head)
{
	node->next = head->first;
	if (head->first)
		head->first->pprev = &node->next;
	head->first = node;
	node->pprev = &head->first;
}

static inline void hlist_del(struct hlist_node *node)
{
	*node->pprev = node->next;
	if (node->next)
		node->next->pprev = node->pprev;
	node->next = NULL;
	node->pprev = NULL;
}

static inline void hlist_del_init(struct hlist_node *node)
{
	if (!hlist_unhashed(node))
		hlist_del(node);
}

/*
 * pos is the struct that contains the node, node is a scratch
 * struct hlist_node pointer.
 */
#define hlist_for_each_entry(pos, node, head, member)				\
	for ((node) = (head)->first;						\
	     (node) &&								\
		((pos) = container_of(node, __typeof__(*(pos)), member), 1);	\
	     (node) = (node)->next)

/* safe against removal of pos: tmp keeps the next node */
#define hlist_for_each_entry_safe(pos, node, tmp, head, member)			\
	for ((node) = (head)->first;						\
	     (node) && ((tmp) = (node)->next, 1) &&				\
		((pos) = container_of(node, __typeof__(*(pos)), member), 1);	\
	     (node) = (tmp))

#endif /* _HSFS_LIST_H */
