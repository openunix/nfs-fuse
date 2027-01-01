#                                               -*- Autoconf -*-
# Process this file with autoconf to produce a configure script.

AC_PREREQ([2.69])
AC_INIT([nfs-fuse], [0.3.6], [steve.shuo.feng@gmail.com])
AC_CONFIG_SRCDIR([fuse/hsfs_main.c])
AC_CONFIG_HEADERS([include/config.h])
AC_CONFIG_AUX_DIR([.])
AC_CONFIG_MACRO_DIR([m4])

AM_INIT_AUTOMAKE([subdir-objects])

# SLES 11SP2 (automake-1.10.1) doesn't have this
m4_ifdef([AM_SILENT_RULES], [AM_SILENT_RULES([yes])])

# Checks for programs.
AC_USE_SYSTEM_EXTENSIONS
AC_PROG_CC
AC_PROG_INSTALL
AM_PROG_CC_C_O
# needed by automake >= 1.12 for static libraries (absent in very old automake)
m4_ifdef([AM_PROG_AR], [AM_PROG_AR])

LT_INIT

# Checks for libraries.
AC_CHECK_LIB([fuse3], [fuse_session_mount], [], [AC_MSG_ERROR([You need libfuse3 to run.])])
# FUSE_USE_VERSION is 310 (include/hsx_fuse.h), so libfuse 3.10 or newer is needed.
AC_MSG_CHECKING([for libfuse >= 3.10])
AS_IF([pkg-config --atleast-version=3.10 fuse3 2>/dev/null],
  [AC_MSG_RESULT([yes])],
  [AC_MSG_RESULT([no]); AC_MSG_ERROR([libfuse 3.10 or newer is required])])

# libnfs: the system's (default), or the submodule contrib/libnfs built and
# linked statically together with nfs-fuse (--with-internal-libnfs).
AC_ARG_WITH([internal-libnfs],
	[AS_HELP_STRING([--with-internal-libnfs],
		[build the libnfs of the submodule contrib/libnfs and link it into nfs-fuse, instead of using the system's libnfs (default: no)])],
	[], [with_internal_libnfs=no])
AM_CONDITIONAL([INTERNAL_LIBNFS], [test "x$with_internal_libnfs" = xyes])

AS_IF([test "x$with_internal_libnfs" = xyes], [
	AS_IF([test ! -f "$srcdir/contrib/libnfs/CMakeLists.txt"],
		[AC_MSG_ERROR([--with-internal-libnfs needs the submodule contrib/libnfs, which is not checked out: run "git submodule update --init contrib/libnfs" and configure again.])])
	AC_PATH_PROG([CMAKE], [cmake])
	AS_IF([test -z "$CMAKE"], [AC_MSG_ERROR([--with-internal-libnfs needs cmake to build contrib/libnfs.])])
	# It is built by libnfs-internal/ before anything else, as a static library.
	LIBNFS_CFLAGS="-I$ac_pwd/libnfs-internal/inst/include"
	# what the submodule's libnfs has (libnfs 8.x: the task style API and NFS_ACL)
	AC_DEFINE([HAVE_RPC_NFS4_COMPOUND_TASK2], [1], [libnfs has rpc_nfs4_compound_task2()])
	AC_DEFINE([HAVE_RPC_NFS3_TASK], [1], [libnfs has rpc_nfs3_getattr_task()])
	AC_DEFINE([HAVE_RPC_NFSACL3], [1], [libnfs has the NFS_ACL client])
], [
# libnfs 5.0.x has rpc_nfs4_compound_async2(), newer ones (the master branch)
# have rpc_nfs4_compound_task2().
AC_CHECK_LIB([nfs], [rpc_nfs4_compound_task2],
	[LIBS="-lnfs $LIBS"
	 AC_DEFINE([HAVE_RPC_NFS4_COMPOUND_TASK2], [1], [libnfs has rpc_nfs4_compound_task2()])],
	[AC_CHECK_LIB([nfs], [rpc_nfs4_compound_async2], [], [AC_MSG_ERROR([You need libnfs 5.0.2 or later.])])])

# NFSv3: libnfs 5.0.x has rpc_nfs3_<proc>_async(), newer ones _task().  The
# NFS_ACL side protocol is in newer ones only; without it ACLs are disabled.
AC_CHECK_LIB([nfs], [rpc_nfs3_getattr_task],
	[AC_DEFINE([HAVE_RPC_NFS3_TASK], [1], [libnfs has rpc_nfs3_getattr_task()])],
	[AC_CHECK_LIB([nfs], [rpc_nfs3_getattr_async], [], [AC_MSG_ERROR([You need libnfs 5.0.2 or later.])])])
AC_CHECK_LIB([nfs], [rpc_nfsacl3_getacl_task],
	[AC_DEFINE([HAVE_RPC_NFSACL3], [1], [libnfs has the NFS_ACL client])],
	[AC_MSG_WARN([libnfs has no NFS_ACL client: NFSv3 ACLs are disabled])])

# Only the public API of libnfs is used (the XDR types, rpc_nfs4_compound_async2,
# the connection calls), so any 5.0.2 or later will do.
LIBNFS_CFLAGS=`pkg-config libnfs --cflags 2>/dev/null`
if pkg-config --exists libnfs 2>/dev/null && ! pkg-config --atleast-version=5.0.2 libnfs; then
	AC_MSG_ERROR([You need libnfs 5.0.2 or later (found `pkg-config --modversion libnfs`).])
fi
])
AC_SUBST(LIBNFS_CFLAGS)

FUSE_CFLAGS=`pkg-config fuse3 --cflags`
AC_SUBST(FUSE_CFLAGS)

# Checks for header files.
AC_HEADER_ASSERT
AC_HEADER_DIRENT
AC_HEADER_MAJOR
AC_HEADER_RESOLV
AC_HEADER_STAT
AC_HEADER_STDBOOL

AC_CHECK_HEADERS([arpa/inet.h fcntl.h libintl.h limits.h memory.h mntent.h netdb.h netinet/in.h paths.h stdlib.h string.h sys/mount.h sys/socket.h sys/time.h syslog.h unistd.h])

AC_CHECK_HEADERS([sys/sysmacros.h poll.h utime.h net/if.h sys/statvfs.h])

AC_CHECK_HEADERS([nfsc/libnfs-raw.h])

# check for sockaddr_storage
dnl Check if sockaddr structure includes a "ss_family"
AC_CHECK_MEMBER([struct sockaddr_storage.ss_family],
                [ AC_DEFINE(HAVE_SOCKADDR_STORAGE,1,[Whether we have sockaddr_Storage]) ],
                [],
                [
#include <sys/types.h>
#include <sys/socket.h>
])

# Checks for types.
AC_TYPE_INT32_T
AC_TYPE_MODE_T
AC_TYPE_OFF_T
AC_TYPE_SIZE_T
AC_TYPE_UID_T


# Checks for structures
AC_CHECK_MEMBERS([struct stat.st_atim])
AC_CHECK_MEMBERS([struct stat.st_atimespec])

# Check for compiler characteristics.
AC_C_INLINE

# Checks for library functions.
AC_FUNC_CHOWN
AC_FUNC_LSTAT_FOLLOWS_SLASHED_SYMLINK
AC_FUNC_MALLOC
AC_FUNC_REALLOC
AC_CHECK_FUNCS([alarm gethostbyname hasmntopt inet_ntoa memset realpath socket strchr strcspn strdup strerror strrchr strstr uname])

# Check for system service
AC_SYS_LARGEFILE

#
# If we're running GCC or clang define _U_ to be "__attribute__((unused))"
# so we can use _U_ to flag unused function parameters and not get warnings
# about them. Otherwise, define _U_ to be an empty string so that _U_ used
# to flag an unused function parameters will compile with other compilers.
#
# XXX - similar hints for other compilers?
#
if test "x$GCC" = "xyes" -o "x$CC" = "xclang" ; then
  AC_DEFINE(_U_, __attribute__((unused)), [Hint to the compiler that a function parameters is not used])
else
  AC_DEFINE(_U_, , [Hint to the compiler that a function parameters is not used])
fi

AC_CONFIG_FILES([Makefile
		 include/Makefile
                 fuse/Makefile
                 libnfs-internal/Makefile
                 nfs3/Makefile
                 nfs4/Makefile
                 man/Makefile
		 lib/Makefile
		 nfs_common/Makefile
		 utils/Makefile
		 tests/Makefile
		])
# The internal libnfs does not exist yet while configure runs: add it to LIBS
# only now, so that no configure test tries to link with it.
AS_IF([test "x$with_internal_libnfs" = xyes],
	[LIBS="$ac_pwd/libnfs-internal/inst/lib/libnfs.a -lpthread $LIBS"])

AC_OUTPUT
