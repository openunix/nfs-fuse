/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * conn.h -- Connection parameters of the NFSv3 mount (formerly the tirpc
 * connection routines of util-linux/mount, 2006 Amit Gud <agud@redhat.com>).
 */

#ifndef _CONN_H
#define _CONN_H

#include <netinet/in.h>

/* What the mount options say about a program: version, protocol, port */
struct pmap {
	unsigned long pm_prog;
	unsigned long pm_vers;
	unsigned long pm_prot;
	unsigned long pm_port;
};

typedef struct {
	char **hostname;
	struct sockaddr_in saddr;
	struct pmap pmap;
} clnt_addr_t;

#define MOUNTPROG		100005
#define MOUNTVERS_NFSV3		3
#define NFS_ACL_PROGRAM		100227
#define NFS_ACL_V3		3

#endif /* _CONN_H */
