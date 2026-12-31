/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Copyright (C) 2012-2026 Feng Shuo <steve.shuo.feng@gmail.com>
 *
 * This file is part of nfs-fuse.
 *
 * nfs-fuse is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your option)
 * any later version.
 *
 * nfs-fuse is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with nfs-fuse.  If not, see <http://www.gnu.org/licenses/>.
 */

/*
 * Returning an error code in a pointer.
 *
 * ERR_PTR(e) is an address a few bytes above the object bad_hsfs_inode, which
 * is never used for anything else; the distance is the error number.  A
 * pointer is an error when it points into that small window.  Error numbers
 * are given as errno values of either sign, and PTR_ERR() returns the
 * positive number.
 */

#ifndef _HSFS_ERR_H
#define _HSFS_ERR_H

#include <errno.h>
#include <stdint.h>

#include <hsfs.h>

extern struct hsfs_inode bad_hsfs_inode;

/* the largest error number that fits in the window */
#define MAX_ERRNO ((long)sizeof(bad_hsfs_inode) - 1)

static inline void *ERR_PTR(long error)
{
	long e = error < 0 ? -error : error;

	if (e > MAX_ERRNO)
		e = MAX_ERRNO;
	return (char *)&bad_hsfs_inode + e;
}

static inline long PTR_ERR(const void *ptr)
{
	return (long)((const char *)ptr - (const char *)&bad_hsfs_inode);
}

static inline long IS_ERR(const void *ptr)
{
	uintptr_t off = (uintptr_t)ptr - (uintptr_t)&bad_hsfs_inode;

	return off > 0 && off <= (uintptr_t)MAX_ERRNO;
}

static inline long IS_ERR_OR_NULL(const void *ptr)
{
	return !ptr || IS_ERR(ptr);
}

#endif /* _HSFS_ERR_H */
