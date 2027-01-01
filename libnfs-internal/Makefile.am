# The libnfs of the submodule contrib/libnfs, built as a static library for
# ./configure --with-internal-libnfs.  Out of tree: the submodule stays clean.
# Nothing here is built without that option (the directory is then not entered).

LIBNFS_SRC = $(abs_top_srcdir)/contrib/libnfs

all-local: inst/lib/libnfs.a

inst/lib/libnfs.a:
	$(CMAKE) -S "$(LIBNFS_SRC)" -B build \
		-DCMAKE_INSTALL_PREFIX="$(abs_builddir)/inst" \
		-DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_BUILD_TYPE=Release \
		-DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
		-DENABLE_TESTS=OFF -DENABLE_UTILS=OFF -DENABLE_EXAMPLES=OFF \
		-DENABLE_DOCUMENTATION=OFF -DENABLE_KRB5=OFF
	$(CMAKE) --build build -j$$(nproc)
	$(CMAKE) --install build

clean-local:
	rm -rf build inst
