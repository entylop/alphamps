#!/bin/bash
# Validate the working tree on macOS, then run the roofline and uncached suites.
#
#   bash benchmarks/joulesort/run_m1.sh INPUT.dat [ROUNDS]
#
# INPUT.dat is an existing gensort -a file (20 GB recommended). Its checksum is
# read with valsort (set VALSORT=... if not on PATH). For SoC energy, first start in another terminal:
#   sudo powermetrics --samplers cpu_power -i 1000 -o ~/pm.txt
# and run this script with PM_LOG=~/pm.txt. Results go to OUT (default below).
# Cold copies and outputs go to the system temp folder (Spotlight-excluded):
# that volume needs about 2.2x the input size free.
set -euo pipefail
cd "$(dirname "$0")/../.."
INPUT=${1:?usage: run_m1.sh INPUT.dat [ROUNDS]}
ROUNDS=${2:-4}
OUT=${OUT:-benchmarks/joulesort/m1-energy.$(date +%Y%m%d-%H%M)}
VALSORT=${VALSORT:-valsort}
for tool in "$VALSORT" clang++ python3; do
    command -v "$tool" >/dev/null || {
        echo "missing $tool (set VALSORT=/path/to/valsort if it is not on PATH)" >&2; exit 1; }
done
VALSORT=$(command -v "$VALSORT")

echo "== build and unit/CLI tests"
make -B intsort
make test

echo "== aligned uncached + --consume-input smoke test (400 MB)"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/joulesort-smoke.XXXXXX")
mv "$tmp" "$tmp.noindex" && tmp=$tmp.noindex  # Keep Spotlight out.
trap 'rm -rf "$tmp"' EXIT
# The first 4M records of the real input; no gensort needed.
head -c 400000000 "$INPUT" > "$tmp/in.dat"
smoke_sum=$("$VALSORT" "$tmp/in.dat" 2>&1 | awk '/Checksum/ {print $2}' || true)
./intsort joulesort --memory-mib 64 --ranges 128 --block-mib 8 --spill-buffer-mib 128 \
    --uncached-input --uncached-spills --uncached-output --full-sync --stats \
    --consume-input "$tmp/in.dat" "$tmp/out.dat" 2>&1 | tee "$tmp/log"
grep -q 'misaligned_output_writes=0 ' "$tmp/log" || { echo "FAIL: misaligned output writes" >&2; exit 1; }
grep -q 'misaligned_spill_writes=0 ' "$tmp/log" || { echo "FAIL: misaligned spill writes" >&2; exit 1; }
[ "$(stat -f %z "$tmp/in.dat")" = 0 ] || { echo "FAIL: input not consumed" >&2; exit 1; }
sorted_sum=$("$VALSORT" "$tmp/out.dat" 2>&1 | tee /dev/stderr | awk '/Checksum/ {print $2}')
[ -n "$smoke_sum" ] && [ "$smoke_sum" = "$sorted_sum" ] || { echo "FAIL: checksum $smoke_sum vs $sorted_sum" >&2; exit 1; }
echo "smoke test passed"

checksum=${CHECKSUM:-}
if [ -z "$checksum" ]; then
    echo "== checksum of $INPUT (set CHECKSUM=... to skip this full read)"
    checksum=$("$VALSORT" "$INPUT" 2>&1 | awk '/Checksum/ {print $2}' || true)
fi
[ -n "$checksum" ] || { echo "could not read the input checksum with valsort" >&2; exit 1; }
echo "checksum $checksum"

mkdir -p "$OUT"
PM=()
if [ -n "${PM_LOG:-}" ]; then PM=(--powermetrics-log "$PM_LOG"); fi
for suite in roofline uncached; do
    echo "== $suite ($ROUNDS rounds) -> $OUT/$suite.jsonl"
    python3 benchmarks/joulesort/energy.py "$suite" "$INPUT" --checksum "$checksum" \
        --rounds "$ROUNDS" --valsort "$VALSORT" ${PM[@]+"${PM[@]}"} > "$OUT/$suite.jsonl"
done
echo "done: $OUT"
