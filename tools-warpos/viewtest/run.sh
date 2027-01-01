#!/bin/sh
# Host tests: sh tools-warpos/viewtest/run.sh path/to/WarpUAE/src/gfx-amigaos
set -e
here=$(cd "$(dirname "$0")" && pwd)
src=${1:?give the path to src/gfx-amigaos}
out=$(mktemp -d)
gcc -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -O1 -fsanitize=address,undefined \
    -I"$here/stub" -I"$src" "$here/view_test.c" "$src/ami-view.c" -o "$out/view_test"
"$out/view_test"
rm -rf "$out"
