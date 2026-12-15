#!/bin/bash
# JouleSort kit for an Apple M6: a quick check first, then optional 1 TB runs.
#
#   bash run_m6.sh quick INPUT [SIZE_GB]    tests on the first 50 GB of INPUT, ~1 hour
#   bash run_m6.sh full INPUT [RUNS]        5 timed sorts of the whole INPUT (1 TB)
#   bash run_m6.sh skewed INPUT [RUNS]      1 timed sort of a skewed-key INPUT
#                                           (generated with gensort -s if missing)
#
# Each stage writes ~/joulesort-m6-results/<stage>-<time>/ and packs it into
# ~/joulesort-m6-<stage>-<time>.tar.gz to send back. See README.md first.
set -euo pipefail

KIT=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$KIT/../../.." && pwd)
HARNESS="$KIT/../energy.py"
STAGE=${1:-}
GENSORT=${GENSORT:-gensort}
VALSORT=${VALSORT:-valsort}
WORK=${WORK:-$HOME/joulesort-m6.noindex}   # Spotlight skips *.noindex folders.
STAMP=$(date +%Y%m%d-%H%M%S)
OUT="$HOME/joulesort-m6-results/$STAGE-$STAMP"

die() { echo "error: $*" >&2; exit 1; }
note() { printf '\n== %s\n' "$*"; }
now() { python3 -c 'import time; print(f"{time.time():.3f}")'; }
free_gb() { df -k "$1" | awk 'NR == 2 {printf "%d", $4 * 1024 / 1e9}'; }   # decimal GB
# valsort exits non-zero on unsorted input but still prints the checksum.
checksum_of() { { "$VALSORT" "$1" 2>&1 || true; } | awk '/Checksum/ {print $2}'; }

case "$STAGE" in
    quick|full|skewed) ;;
    *) sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac
[ "$(uname -sm)" = "Darwin arm64" ] || die "run this on an Apple Silicon Mac"
for tool in "$VALSORT" clang++ make python3; do
    command -v "$tool" >/dev/null ||
        die "missing $tool (see README.md: valsort, Xcode command line tools)"
done
VALSORT=$(command -v "$VALSORT")
GENSORT=$(command -v "$GENSORT" || true)   # Only needed for skewed inputs.
INPUT=${2:-}
[ -n "$INPUT" ] || die "give the path to the input file (see README.md)"
case "$INPUT" in /*) ;; *) INPUT="$PWD/$INPUT" ;; esac

MEM_BYTES=$(sysctl -n hw.memsize)
PCORES=$(sysctl -n hw.perflevel0.physicalcpu 2>/dev/null || sysctl -n hw.physicalcpu)
# Leaf budget: 60% of RAM, at most 16 GiB. With 128 ranges a 1 TB leaf needs
# about 9 GB; below ~11 GiB let the sorter choose the range count instead.
MEM_MIB=$(( MEM_BYTES * 6 / 10 / 1048576 ))
[ "$MEM_MIB" -gt 16384 ] && MEM_MIB=16384
RANGES=(--ranges 128)
[ "$MEM_MIB" -lt 11264 ] && RANGES=()
SORT_FLAGS=(--threads "$PCORES" --memory-mib "$MEM_MIB" ${RANGES[@]+"${RANGES[@]}"}
            --block-mib 16 --spill-buffer-mib 128 --full-sync --stats)
# Extra intsort flags for experiments, e.g.
#   JOULE_EXTRA_FLAGS="--uncached-spills --uncached-output --spill-writers 4" bash run_m6.sh full ...
if [ -n "${JOULE_EXTRA_FLAGS:-}" ]; then
    # shellcheck disable=SC2206
    SORT_FLAGS+=(${JOULE_EXTRA_FLAGS})
fi

mkdir -p "$OUT" "$WORK"
exec > >(tee -a "$OUT/console.log") 2>&1
echo "stage $STAGE, results in $OUT"

# Keep the Mac awake (the display may still sleep) while this script runs.
caffeinate -is -w $$ &

PM_PID=""; KEEPALIVE=""
start_sudo() {  # Ask for the password once, then keep sudo's timestamp fresh.
    [ -n "$KEEPALIVE" ] && return
    sudo -v
    ( while kill -0 $$ 2>/dev/null; do sudo -n true; sleep 60; done ) &
    KEEPALIVE=$!
}
finish() {
    status=$?
    [ -n "$PM_PID" ] && sudo -n kill "$PM_PID" 2>/dev/null || true
    [ -n "$KEEPALIVE" ] && kill "$KEEPALIVE" 2>/dev/null || true
    tar -czf "$HOME/joulesort-m6-$STAGE-$STAMP.tar.gz" -C "$(dirname "$OUT")" "$(basename "$OUT")" 2>/dev/null || true
    if [ "$status" = 0 ]; then
        echo; echo "Done. Please send back: ~/joulesort-m6-$STAGE-$STAMP.tar.gz"
    else
        echo; echo "FAILED (exit $status). Please send back ~/joulesort-m6-$STAGE-$STAMP.tar.gz anyway."
    fi
}
trap finish EXIT

note "system information"
{
    date; sw_vers
    sysctl hw.model machdep.cpu.brand_string hw.memsize hw.perflevel0.physicalcpu hw.perflevel1.physicalcpu
    echo "leaf budget ${MEM_MIB} MiB, sort flags: ${SORT_FLAGS[*]}"
    pmset -g batt; pmset -g | grep -i -E 'lowpowermode|powermode' || true
    df -h / "$WORK"; mdutil -s / 2>&1 || true
    echo "local snapshots:"; tmutil listlocalsnapshots / 2>&1 || true
    git -C "$ROOT" rev-parse HEAD 2>/dev/null || echo "not a git checkout"
    (cd "$ROOT" && shasum -a 256 main.cpp joulesort.cpp joulesort.h radix_sort.h)
    clang++ --version | head -1
} > "$OUT/system.txt" 2>&1
cat "$OUT/system.txt"
if pmset -g batt | grep -q InternalBattery; then
    echo "NOTE: this Mac has a battery. Keep it on AC and fully charged so it neither"
    echo "charges nor discharges during the runs; otherwise wall power is wrong."
fi

note "build and tests"
(cd "$ROOT" && make -B CPU=native intsort && make test) > "$OUT/build.log" 2>&1 ||
    { cat "$OUT/build.log"; die "build or tests failed"; }
tail -3 "$OUT/build.log"

note "chip power logging (powermetrics needs your password once)"
if [ "${NO_POWER:-0}" = 1 ]; then
    echo "skipped (NO_POWER=1)"
else
    start_sudo
    sudo powermetrics --samplers cpu_power -i 1000 -o "$OUT/powermetrics.txt" >/dev/null 2>&1 &
    PM_PID=$!
    sleep 3
    [ -s "$OUT/powermetrics.txt" ] || die "powermetrics did not start"
    echo "logging to $OUT/powermetrics.txt"
fi
PM_FLAGS=()
[ -n "$PM_PID" ] && PM_FLAGS=(--powermetrics-log "$OUT/powermetrics.txt")

harness() {  # suite input checksum rounds label
    python3 "$HARNESS" "$1" "$2" --checksum "$3" --rounds "$4" --valsort "$VALSORT" \
        --threads "$PCORES" --memory-mib "$MEM_MIB" --ranges 128 --block-mib 16 \
        --spill-buffer-mib 128 ${PM_FLAGS[@]+"${PM_FLAGS[@]}"} \
        > "$OUT/$5.jsonl" 2> >(tee "$OUT/$5.log" >&2)
}

if [ "$STAGE" = quick ]; then
    SIZE_GB=${3:-50}
    [ -f "$INPUT" ] || die "no input file at $INPUT"
    [ "$(stat -f %z "$INPUT")" -ge $(( SIZE_GB * 1000000000 )) ] ||
        die "$INPUT is smaller than ${SIZE_GB} GB"
    # Sample + cold copy + spills (or output), plus slack.
    NEED=$(( SIZE_GB * 33 / 10 + 20 ))
    [ "$(free_gb "$WORK")" -ge "$NEED" ] || die "need ${NEED} GB free on the internal disk"

    note "copy the first ${SIZE_GB} GB of the input"
    head -c $(( SIZE_GB * 1000000000 )) "$INPUT" > "$WORK/sample.dat"
    SUM=$(checksum_of "$WORK/sample.dat"); echo "checksum $SUM"
    note "storage floor vs sort (roofline suite)"
    harness roofline "$WORK/sample.dat" "$SUM" 2 roofline
    note "cached vs uncached sort"
    harness uncached "$WORK/sample.dat" "$SUM" 2 uncached
    rm -f "$WORK/sample.dat"

    if [ -n "$GENSORT" ]; then
        note "generate ${SIZE_GB} GB skewed input"
        "$GENSORT" -a -s $(( SIZE_GB * 10000000 )) "$WORK/skewed.dat"
        SUM=$(checksum_of "$WORK/skewed.dat"); echo "checksum $SUM"
        note "skewed-key sort"
        harness base "$WORK/skewed.dat" "$SUM" 2 skewed
        rm -f "$WORK/skewed.dat"
    else
        note "skewed-key sort skipped (gensort not found)"
    fi
    exit 0
fi

# Full and skewed stages: sort the whole input; output goes to the internal disk.
if [ "$STAGE" = full ]; then RUNS=${3:-5}; else RUNS=${3:-1}; fi
OUTPUT="$WORK/sorted.dat"
rm -f "$OUTPUT"
if [ ! -f "$INPUT" ]; then
    [ "$STAGE" = skewed ] || die "no input file at $INPUT"
    [ -n "$GENSORT" ] || die "gensort is needed to generate the skewed input"
    note "generate 1 TB skewed input at $INPUT (this takes a long time)"
    "$GENSORT" -a -s 10000000000 "$INPUT"
fi
SIZE=$(stat -f %z "$INPUT")
[ $(( SIZE % 100 )) = 0 ] || die "$INPUT is not whole 100-byte records"
[ "$SIZE" = 1000000000000 ] || echo "NOTE: $INPUT holds $(( SIZE / 100 )) records; the benchmark size is 10^10."
# Room for spills, then output, beside the existing input.
NEED=$(( SIZE / 1000000000 + SIZE / 20000000000 + 1 ))
[ "$(free_gb "$WORK")" -ge "$NEED" ] || die "need ${NEED} GB free on the internal disk"
MOUNT=$(df -P "$INPUT" | awk 'NR == 2 {m = $6; for (i = 7; i <= NF; i++) m = m " " $i; print m}')
if [ "$(stat -f %d "$INPUT")" = "$(stat -f %d "$WORK")" ]; then
    COLD=purge   # Input on the internal disk: drop the whole file cache.
    start_sudo
else
    COLD=remount # Input on another volume: unmounting drops its cached pages.
    DEV=$(diskutil info "$MOUNT" | awk -F': *' '/Device Node/ {print $2}')
    [ -n "$DEV" ] || die "cannot find the device for $MOUNT"
    mdutil -s "$MOUNT" 2>&1 | grep -qi disabled ||
        echo "WARNING: Spotlight is on for $MOUNT; run: sudo mdutil -i off \"$MOUNT\""
fi
echo "input on $MOUNT; cold reads by $COLD"
if tmutil listlocalsnapshots / 2>/dev/null | grep -q com.apple; then
    echo "WARNING: Time Machine local snapshots exist; they can keep freed spill space allocated."
fi

# The checksum is cached in the kit's folder, keyed by the input's name, size and date.
SUMFILE="$WORK/$(basename "$INPUT").$SIZE.$(stat -f %m "$INPUT").checksum"
if [ -n "${CHECKSUM:-}" ]; then
    echo "$CHECKSUM" > "$SUMFILE"
elif [ ! -s "$SUMFILE" ]; then
    note "input checksum (reads the whole input once; cached for later runs)"
    checksum_of "$INPUT" > "$SUMFILE"
fi
SUM=$(cat "$SUMFILE"); echo "input checksum $SUM"
[ -n "$SUM" ] || die "could not read the input checksum"

note "wall meter"
echo "Start your wall power meter logging now (at least one sample per second),"
echo "with its clock set correctly: each run's start and end times are recorded."
if [ -t 0 ]; then read -r -p "Press Enter when it is logging... " _; fi

make_cold() {
    if [ "$COLD" = purge ]; then
        sync
        sudo -n purge || die "sudo purge failed"
    else
        diskutil unmount "$MOUNT" >/dev/null || die "cannot unmount $MOUNT (close anything using it)"
        diskutil mount "$DEV" >/dev/null || die "cannot remount $DEV"
        [ -f "$INPUT" ] || die "$MOUNT came back at a different path"
    fi
}

for run in $(seq 1 "$RUNS"); do
    note "run $run of $RUNS"
    rm -f "$OUTPUT"
    make_cold
    sleep 10   # Let the disks settle; also leaves an idle gap in the meter log.
    start=$(now)
    if ! "$ROOT/intsort" joulesort "${SORT_FLAGS[@]}" "$INPUT" "$OUTPUT" 2> "$OUT/run-$run.log"; then
        cat "$OUT/run-$run.log"; die "run $run: the sort failed"
    fi
    end=$(now)
    cat "$OUT/run-$run.log"
    { "$VALSORT" "$OUTPUT" 2>&1 || true; } | tee "$OUT/valsort-$run.log"
    python3 - "$OUT" "$run" "$start" "$end" "$SUM" "$KIT/.." <<'EOF'
import json, re, sys
from pathlib import Path
out, run, start, end, expected, harness = sys.argv[1:]
out, start, end = Path(out), float(start), float(end)
sys.path.insert(0, harness)
from energy import energy
log = (out / f"run-{run}.log").read_text()
check = (out / f"valsort-{run}.log").read_text()
checksum = re.search(r"Checksum:\s*([0-9a-fA-F]+)", check)
line = dict(run=int(run), start=start, end=end, seconds=end - start,
            valsort_ok="SUCCESS" in check and checksum is not None
                       and int(checksum[1], 16) == int(expected, 16),
            duplicates=int(re.search(r"Duplicate keys:\s*(\d+)", check)[1])
                       if "Duplicate keys" in check else None,
            **dict(re.findall(r"(\w+)=([\d.e+-]+)", log)))
pm = out / "powermetrics.txt"
if pm.exists():
    line["cpu_energy_j"] = energy(pm, start, end)
with open(out / "runs.jsonl", "a") as f:
    f.write(json.dumps(line) + "\n")
print(f"run {run}: {line['seconds']:.1f} s, valsort {'OK' if line['valsort_ok'] else 'FAILED'}"
      + (f", chip {line['cpu_energy_j']:.0f} J" if line.get("cpu_energy_j") else ""))
EOF
    grep -q '"valsort_ok": true' <(tail -1 "$OUT/runs.jsonl") || die "run $run failed validation"
done
rm -f "$OUTPUT"

note "summary"
python3 - "$OUT/runs.jsonl" <<'EOF'
import json, statistics, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
secs = [r["seconds"] for r in rows]
print(f"{len(rows)} runs: median {statistics.median(secs):.1f} s, "
      f"mean {statistics.mean(secs):.1f} s" + (f" ± {statistics.stdev(secs):.1f}" if len(secs) > 1 else ""))
joules = [r["cpu_energy_j"] for r in rows if r.get("cpu_energy_j")]
if joules:
    print(f"chip energy: mean {statistics.mean(joules):.0f} J (powermetrics; not wall energy)")
print("Wall energy: integrate the meter log between each run's start and end in runs.jsonl.")
EOF
