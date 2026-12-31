#!/bin/sh -e

printf 'cleaning up .'

# Clean up the generated crud
for FILE in ar-lib compile config.guess config.sub depcomp install-sh \
	    ltmain.sh missing mkinstalldirs test-driver \
	    aclocal.m4 configure config.h.in include/config.h.in \
	    m4/libtool.m4 m4/ltoptions.m4 m4/ltsugar.m4 m4/ltversion.m4 \
	    m4/lt~obsolete.m4; do
    rm -f "$FILE"
    printf '.'
done

rm -rf autom4te.cache
printf '.'

find . -type f -name 'Makefile.in' -print0 | xargs -r0 rm -f --
find . -type f -name 'Makefile' -print0 | xargs -r0 rm -f --

echo ' done'

if test x"${1}" = x"clean"; then
    exit
fi

mkdir -p m4
aclocal -I m4
libtoolize --force --copy
autoheader
automake --add-missing --copy --gnu # -Wall
autoconf # -Wall
