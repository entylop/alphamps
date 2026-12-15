#!/bin/sh
# Build the vendored gensort and valsort 1.5 (src/gensort-1.5), patched to
# build on macOS, and check that they agree on a small file.
#
# Usage: build.sh [INSTALL_DIR]
#   With INSTALL_DIR, copy gensort and valsort there (for example /usr/local/bin).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
src="$here/src/gensort-1.5"
make -C "$src"

# Self-check: valsort must count every record and report the checksum gensort
# printed. valsort also reports the file as unordered, which is expected here.
check=$(mktemp -d)
trap 'rm -rf "$check"' EXIT
if ! "$src/gensort" -a -c 1000 "$check/check.dat" 2> "$check/gensort.txt"; then
    echo "error: gensort failed:" >&2
    cat "$check/gensort.txt" >&2
    exit 1
fi
"$src/valsort" "$check/check.dat" > "$check/valsort.txt" 2>&1 || true
expected=$(tr -d '[:space:]' < "$check/gensort.txt")
if ! grep -q "^Records: 1000$" "$check/valsort.txt" ||
   ! grep -q "^Checksum: $expected$" "$check/valsort.txt"; then
    echo "error: gensort/valsort self-check failed" >&2
    cat "$check/valsort.txt" >&2
    exit 1
fi
echo "gensort and valsort built in $src (self-check passed)"

if [ $# -ge 1 ]; then
    # /usr/local/bin is owned by root on macOS; use sudo there if needed.
    if [ -w "$1" ]; then cp "$src/gensort" "$src/valsort" "$1"/
    else sudo cp "$src/gensort" "$src/valsort" "$1"/
    fi
    echo "installed to $1"
fi
