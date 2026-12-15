#!/bin/sh
# Build gensort and valsort 1.5 on macOS.
#
# Usage: build.sh SOURCE
#   SOURCE is the gensort 1.5 source tarball (gensort-1.5.tar.gz) or the
#   directory it extracts to. Download it from https://www.ordinal.com/gensort.html
#
# The upstream sources assume Linux. This script makes three edits, each safe
# to apply more than once, then runs make:
#   1. sump.c: define O_DIRECT as 0 (macOS has no O_DIRECT; files are simply
#      opened without the direct-I/O hint).
#   2. sump.c: use the XSI strerror_r, which returns int on macOS, then return
#      the message buffer.
#   3. Makefile: drop -lrt (on macOS those functions are in libc).
set -eu

if [ $# -ne 1 ]; then
    echo "usage: $0 gensort-1.5.tar.gz | gensort-1.5/" >&2
    exit 2
fi

source=$1
if [ -f "$source" ]; then
    work=$(dirname "$source")
    tar xzf "$source" -C "$work"
    dir="$work/gensort-1.5"
else
    dir=$source
fi
if [ ! -f "$dir/sump.c" ] || [ ! -f "$dir/Makefile" ]; then
    echo "error: $dir does not look like the gensort 1.5 sources" >&2
    exit 1
fi

cd "$dir"
if ! grep -q '^#define O_DIRECT 0$' sump.c; then
    perl -0pi -e 's/^/#ifndef O_DIRECT\n#define O_DIRECT 0\n#endif\n/' sump.c
fi
perl -pi -e 's/return \(strerror_r\(error, err_buf, err_buf_size\)\);/strerror_r(error, err_buf, err_buf_size); return err_buf;/' sump.c
perl -pi -e 's/\s*-lrt\b//g' Makefile

make

# Quick self-check: valsort must accept a small generated file.
check=$(mktemp -d)
trap 'rm -rf "$check"' EXIT
./gensort -a -c 1000 "$check/check.dat" 2> "$check/gensort.txt"
./valsort "$check/check.dat" > "$check/valsort.txt" 2>&1
echo
echo "gensort and valsort built in $(pwd)"
echo "self-check: gensort checksum $(cat "$check/gensort.txt"), valsort:"
cat "$check/valsort.txt"
