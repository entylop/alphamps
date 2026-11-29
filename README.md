# Sorting on Apple Silicon

A small C++20 program that sorts raw **8-, 16-, 32-, or 64-bit integers** in
ascending numeric order. Defaults: unsigned 64-bit integers, little-endian files.
Signed values use two's-complement representation. Output keeps the input format;
files have no header, separators, or padding.

## Build and run

Requires macOS, Apple Command Line Tools (`xcode-select --install`), and `make`.
The default ARM build targets the host CPU and uses no third-party libraries.

```sh
make
./intsort sort --bits 32 input.bin output.bin
./intsort sort --bits 64 --signed input.bin output.bin
./intsort sort --bits 16 --big-endian input.bin output.bin
./intsort sort --bits 32 --threads 12 input.bin output.bin
./intsort --help
```

Create a sample and check its result with Python:

```sh
python3 -c 'import struct; open("input.bin", "wb").write(struct.pack("<5I", 9, 2, 4294967295, 0, 2))'
./intsort sort --bits 32 input.bin output.bin
python3 -c 'import struct; print(struct.unpack("<5I", open("output.bin", "rb").read()))'
# (0, 2, 2, 9, 4294967295)
```

The entire file must fit in memory. The sorter uses at most approximately twice the input
size plus about 35 KiB per active worker. Empty files work; partial integers are
rejected. The output is written to a temporary file beside the destination and
renamed after a successful write, so the input and output may be the same path.
Existing output is replaced. New output has private permissions (0600); replacing
a path does not preserve its metadata and replaces a symlink itself. Rename provides
atomic visibility, not a power-loss durability guarantee.

## How it uses the M3 Max

- Large inputs first partition on the highest varying byte. Workers then sort
  independent buckets using local LSD radix passes, keeping their smaller working
  sets in cache. A worker collects all lower-byte histograms in one scan rather
  than rescanning for counts on every pass. A dynamic bucket queue balances work
  without exceeding the requested worker limit.
- Small inputs and uneven bucket distributions retain the parallel LSD path.
  A NEON scan detects constant byte positions and skips their passes. Inputs that
  vary in just one byte use histogram counts to reconstruct the sorted values
  directly, without allocating the scratch buffer.
- Ordered input gets a parallel order check (including chunk boundaries), followed
  by an immediate return or parallel reversal. Random inputs usually reject this
  path after a few comparisons. Scratch storage is left uninitialized because
  every destination value is written before it is read.
- ARM NEON processes 128 bits at a time for signed-key conversion, byte swapping,
  and the variation scan. Signed integers become sortable unsigned keys by flipping
  each integer's top bit; the conversion is reversed after sorting.
- Grand Central Dispatch runs histogram and scatter work in parallel at
  user-initiated QoS. The default worker limit comes from the performance-core
  count, rather than hard-coding one M3 Max configuration. macOS controls actual
  core placement. `--threads` overrides the limit; small inputs use fewer workers.
- Per-worker histograms are aligned to 128 bytes. Each worker buffers a 128-byte
  burst per radix bucket for the initial partition or full-array LSD passes;
  cache-local bucket passes use direct stores. Chunks write disjoint output
  slices without atomic value operations. Inputs below 128 integers use `std::sort`.
- `-O3 -mcpu=native` lets Apple Clang tune generated code for the target CPU.

This is a CPU implementation. Its NEON and GCD choices follow Apple's guidance on
[tuning CPU performance for Apple silicon](https://developer.apple.com/documentation/apple-silicon/tuning-your-code-s-performance-for-apple-silicon).
It has a scalar/sequential fallback for other CPUs. To target a different Apple
CPU supported by your compiler, use e.g. `make -B CPU=apple-m3`.

## Validate and benchmark

```sh
make test
make sanitize
./intsort bench --bits 64 --count 4000000 --threads 12 --repeats 7
./intsort bench --bits 64 --count 4000000 --threads 1 --repeats 7
./intsort bench --bits 32 --count 4000000 --threads 12 --repeats 7
```

Tests compare exact output against `std::sort` and an independent Python integer
oracle across all widths, signedness, byte orders, edge values, duplicate-heavy
inputs, sorted/reversed inputs, constant byte positions, and parallel boundaries.
Additional cases cover the bucket-sort threshold, highly skewed top bytes,
constant middle bytes, and order violations exactly between worker chunks.
CLI checks include malformed files, invalid options, failed output writes, and
same-path input/output. `sanitize` runs the C++ tests with AddressSanitizer and
UndefinedBehaviorSanitizer. Python 3 is needed only for CLI tests and the example.

The benchmark uses reproducible uniform random input, alternates execution order,
reports median times, and verifies exact equality after every repetition. It includes
scratch allocation and signed conversion, excludes input generation/copies and file
I/O, and compares against single-threaded `std::sort`. Throughput is input bytes
divided by sort time, not total memory traffic. Benchmark memory peaks near four
times the input size. Results depend on input distribution, size, and system load.

Measured locally on October 15, 2026, with Apple Clang 21 and an M3 Max
(12 performance + 4 efficiency cores), using 4,000,000 unsigned random integers
and seven repetitions:

| Width | Worker limit | Radix median | `std::sort` median | Speedup |
| --- | ---: | ---: | ---: | ---: |
| 64 bits | 12 (automatic) | 5.856 ms | 108.022 ms | 18.45× |
| 64 bits | 1 | 37.746 ms | 107.726 ms | 2.85× |
| 32 bits | 12 | 2.947 ms | 105.094 ms | 35.66× |

For a direct comparison with the previous implementation, a separate paired
benchmark alternated the old and new sorters in the same process, using seed 42,
seven repetitions, 12 workers, and exact verification against `std::sort`:

| Width | Integers | Previous median | Current median | Improvement |
| --- | ---: | ---: | ---: | ---: |
| 64 bits | 4,000,000 | 15.698 ms | 4.532 ms | 3.46× |
| 32 bits | 4,000,000 | 5.632 ms | 2.557 ms | 2.20× |
| 64 bits | 16,000,000 | 69.886 ms | 22.492 ms | 3.11× |
| 32 bits | 16,000,000 | 22.860 ms | 9.936 ms | 2.30× |

The paired checks also covered equal values, narrow ranges, sorted and reversed
input, and a top byte with 99.9% of values in one bucket. Cache state and execution
order differ from the standalone CLI benchmark, so its absolute timings differ.

These are in-memory timings against a single-threaded baseline, not file-sorting
or universal speedup claims. The recorded 12-worker runs use the performance-core
count as a task limit; the scheduler decides where those tasks run.

## JouleSort Indy

The `joulesort` command sorts a single file of 100-byte records by its first 10
bytes in unsigned lexicographic order. It preserves all record bytes and keeps
equal keys in input order. Use ASCII input from the official
[gensort and valsort tools](https://www.ordinal.com/gensort.html).

```sh
make
gensort -a -c 4000000 input.dat
/usr/bin/time -p ./intsort joulesort --threads 8 input.dat output.dat
valsort output.dat
```

Compare the record count and checksum reported by `valsort` with the input count
and the checksum printed by `gensort -c`. Choose a fresh output path for each run.
The sorter flushes the output file with `fsync` before publishing it, and the
external time includes program startup and scratch cleanup.

In-memory sorting partitions compact 16-byte key/index entries across workers.
Workers continue partitioning large groups in place by the remaining key bytes,
then use `std::sort` for groups of up to 256 entries. The original record index
breaks ties and keeps equal keys in input order. The sorter gathers whole
records into sequential output writes. If the input exceeds
the leaf memory budget, the sorter buffers and spills disjoint key ranges into a
private scratch directory beside the output. Only oversized ranges are
partitioned again. Reading the ranges in key order avoids a record-by-record
merge. Temporary files contain complete, uncompressed records.

`--memory-mib` defaults to 1024 and budgets the records and indexes in one
in-memory leaf. I/O buffers, worker state, and the OS file cache use additional
memory. By default partitioning uses up to 64 MiB of range write buffers plus
four 8 MiB blocks (input, two classified blocks, and the output buffer). Sorted
leaves need one output block. Classification and an ordered writer run in
parallel. Per-worker histograms assign disjoint slices in input order.

### Apple M1 Pro — tested configuration for 10 GB

On the 16 GB M1 Pro with six performance cores, use six workers, automatic
ranges, and a 64 MiB leaf budget for the 100-million-record sample. This
configuration finished in one spill pass in both measured runs.

```sh
make -B CPU=native intsort
./intsort joulesort --threads 6 --memory-mib 64 --stats \
  joule-100m-input.dat joule-100m-sorted.dat
```

Run the command where the input file lives, or supply its full path. Choose a
fresh output filename for each run.

### Apple M6 — proposed configuration for 1 TB

Build on the M6 and start with 128 ranges if it has enough free unified
memory for a 16 GiB leaf budget. Validation of this configuration on the M6 is pending. Replace the paths with
the mounted input and output volumes. The output file must be new.

```sh
make -B CPU=native intsort
./intsort joulesort --memory-mib 16384 --ranges 128 --block-mib 16 \
  --spill-buffer-mib 128 --stats /Volumes/Input/joule-1tb.dat /Volumes/Output/sorted.dat
```

The automatic worker setting uses the detected performance-core count. Use
`--threads N` to set the base worker count, `--partition-threads N` to tune
the partition worker budget (one slot for the writer), and `--gather-threads N` to tune output gathering. A writer can
overlap classification. Larger blocks expose more parallelism to both phases.
The explicit range count bins the first two ASCII key bytes into ordered ranges.
With 128 roughly equal ranges, a 1 TB ASCII input averages about 9.1 GB of
records and indexes per leaf. With less RAM, lower `--memory-mib` and omit
`--ranges` to select the fanout from the input size and budget. Oversized or
skewed ranges fall back to recursive byte partitioning.

A nominal 2 TB system disk cannot hold both 1 TB files plus macOS. Put the
input on a separate volume and leave more than 1 TB actually free on the output
volume. Scratch lives beside the output. Consumed partitions are reclaimed as
output grows. Recursive splitting temporarily requires additional space for
the range being repartitioned. The sorter checks available bytes before
starting and before each recursive spill. These checks do not reserve space.

For the full input, look for `spill_bytes=1000000000000` and
`max_partition_depth=1`. Times cover partitioning (including overlapped I/O),
leaf reads, leaf sorts, gathering, output writes, and the final fsync. Compare
wall energy on the target Mac at the same memory budget and cache conditions.

### Measuring disk I/O on macOS

Add `--full-sync` to require a successful `F_FULLFSYNC` on the final output
before publishing it. A failed request exits with an error. The default uses
`fsync`. The `fsync_s` statistic times whichever operation was selected.

Use `--uncached-input`, `--uncached-spills`, and `--uncached-output`
individually or together to request `F_NOCACHE` on the selected file handles.
The spills option covers creation, append reopens, and rereads. Each setting
applies to handles opened by this process. Prepare cold input separately.

With `--stats`, `spill_writes` counts successful spill write system calls
and `mean_spill_write_bytes` is the total spill bytes divided by that count,
rounded down. `spill_append_reopens` counts temporary reopens for appending
after the descriptor budget is reached. Compare 128 ranges with 128 MiB of
spill buffers against 512 ranges with 512 MiB to keep the per-range buffer
near 1 MiB. Keep the leaf budget, worker count, and input fixed.

On the M1 Pro, eight 10 GB runs used six workers, a 160 MiB leaf budget,
16 MiB blocks, and `--full-sync`. Before each run, the harness wrote a fresh
input copy with `F_NOCACHE` and verified with `mincore` that zero input pages
were resident. Times below include process launch and exit. Each run spilled
10 GB once, reported a successful full flush and zero append reopens, and
passed valsort with checksum `2faf0ab746e89a8`.

| Ranges | Spill buffer (MiB) | Uncached handles | Elapsed (s) | Spill writes |
| ---: | ---: | --- | ---: | ---: |
| 128 | 128 | None | 16.89, 16.07 | 9,602 |
| 512 | 512 | None | 16.88, 16.31 | 9,787 |
| 512 | 128 | None | 18.47 | 38,401 |
| 128 | 128 | Input | 17.88 | 9,602 |
| 128 | 128 | Spills | 14.77 | 9,602 |
| 128 | 128 | Output | 14.83 | 9,602 |

At matched per-range buffering, both range counts had similar elapsed times.
The smaller per-range buffers quadrupled write calls. Gather time ranged from
0.69 to 0.89 s. Each uncached mode was sampled once; repeat on the target M6
with a wall meter before choosing an energy configuration.

The active [JouleSort benchmark](https://sortbenchmark.org/) uses 10 billion
records (1 TB). For an official measurement, follow the
[Sort Benchmark FAQ](https://sortbenchmark.org/FAQ.html) for cold input reads,
external timing, synchronized AC wall-power sampling, and five consecutive
runs. The example above is a reduced-size timing and correctness check.

With the original comparison-sort implementation, the median external wall-clock
times on the 4-million-record ASCII sample over
five local runs per configuration were 0.446 s with one worker, 0.211 s with
eight workers, and 0.450 s with eight workers and forced spilling (128 MiB).
The input cache was left warm between runs. All 15 outputs passed `valsort` with
checksum `1e853107b045ee` and zero duplicate keys.

On the 100-million-record (10 GB) ASCII sample, the median external wall-clock
time was 17.420 s with the original comparison sort and 16.127 s with the hybrid,
using eight workers and a 1 GiB leaf budget. Three runs per version alternated
execution order without clearing the file cache. The checked outputs were
byte-for-byte identical and passed `valsort` with checksum `2faf0ab746e89a8`.

On a 16 GB M1 Pro with six performance cores, the 10 GB input with a 64 MiB
leaf budget took 22.74 and 23.18 s with the previous binary. The native build
with automatic ranges took 13.55 and 14.70 s, using six workers in both cases.
The final build also took 13.93 s with 128 ranges, 160 MiB of leaf memory,
16 MiB blocks, and 128 MiB of spill buffers. All three final runs reported
10,000,000,000 spill bytes at depth one and passed valsort with the same input
checksum. These local comparisons used external elapsed time and an uncontrolled
filesystem cache.
