#!/bin/sh
# Cross build for WarpOS. Needs ppc-warpos-gcc in /gg (see docs/README.warpos).
# Usage: build-warpos.sh [configure options]
# The tree does not build out of tree, so it is mirrored into $BUILDDIR first.
set -e
src=$(cd "$(dirname "$0")" && pwd)
bld=${BUILDDIR:-$src/../build-warpos}
PATH=/gg/bin:$PATH
mkdir -p "$bld"
(cd "$src" && tar cf - --exclude=.git .) | (cd "$bld" && tar xpf - --keep-newer-files 2>/dev/null) || true
cd "$bld"
chmod +x configure config.sub config.guess install-sh missing depcomp compile mkinstalldirs src/tools/configure
if [ ! -f config.status ] || [ $# -gt 0 ]; then
  # keep make from trying to rerun the autotools
  touch aclocal.m4; sleep 1
  find . -name Makefile.in -exec touch {} +
  touch src/sysconfig.h.in src/tools/sysconfig.h.in; sleep 1
  touch configure src/tools/configure
  CC=ppc-warpos-gcc AR=ppc-warpos-ar RANLIB=ppc-warpos-ranlib \
  CFLAGS="-O2 $XCFLAGS" CC_FOR_BUILD=gcc CFLAGS_FOR_BUILD="-O1 -w -fcommon" \
  ./configure --build=x86_64-pc-linux-gnu --host=powerpc-unknown-warpos \
    --without-x --without-sdl --without-caps --disable-ui "$@"
fi
make $MAKEOPTS -j"$(nproc)"
