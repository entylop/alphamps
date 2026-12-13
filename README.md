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
ranges, a 256 MiB leaf budget, 8 MiB blocks, and 128 MiB of spill buffers for
the 100-million-record sample. Leave file caching enabled. Across three
confirmation runs per configuration, median external time fell from 14.44 s
with the earlier 64 MiB leaf and spill budgets to 12.73 s. Spill writes fell
from 32,443 to 19,115. The tuned runs took 12.29–13.95 s.

The two parameter sweeps comprised 24 runs. Every run began with zero resident
input pages, requested a full output flush, spilled 10 GB once, and passed
valsort with the input checksum. Elapsed times exclude input preparation and
validation. Wall energy was not measured.

```sh
make -B CPU=native intsort
./intsort joulesort --threads 6 --memory-mib 256 --block-mib 8 \
  --spill-buffer-mib 128 --full-sync --stats \
  joule-100m-input.dat joule-100m-sorted.dat
```

Run the command where the input file lives, or supply its full path. Choose a
fresh output filename for each run.

#### M1 Pro implementation experiments

Using the configuration above, four balanced rounds compared the production
sorter with three independent prototypes. Each column reports a median over
four runs. RSS is peak resident memory of the sorter process.

| Implementation | End-to-end time | Peak RSS | Spill writes |
| --- | ---: | ---: | ---: |
| Production sorter | 13.50 s | 431 MiB | 19,115 |
| Scatter directly into partition write buffers | 15.00 s | 495 MiB | 50,262 |
| Three-block queue with an ordered writer | 15.21 s | 439 MiB | 19,115 |
| Read the next leaf while sorting the current leaf | 14.95 s | 643 MiB | 19,115 |

Prefetch reduced foreground leaf-read waits from 2.43 s to 0.05 s. Median
output-write time rose from 2.45 s to 5.18 s. In a separate write-size check,
direct scatter with 288 MiB of spill buffers averaged 529 kB per write and took
13.05 and 16.06 s. The production sorter averaged 523 kB per write and took
13.59 and 13.45 s. All 20 cold-input runs completed a full flush and passed
valsort. The production implementation had the lowest median elapsed time.

The [benchmark harness, prototype patches, and M6 instructions](benchmarks/joulesort/README.md) reproduce these comparisons and the literature experiments below.

#### Techniques from the external sorting literature

Three prototypes were compared independently on the 10 GB M1 Pro input with
six workers. Each series alternated four control and four prototype runs in
balanced order. The table gives median external times. Every run started with
zero resident input pages, completed one spill pass and a full output flush,
and passed valsort with the input checksum.

| Technique | Control | Prototype | Observation |
| --- | ---: | ---: | --- |
| Retain part of each key range in RAM | 15.24 s | 15.02 s | Temporary writes fell from 10.00 GB to 8.12 GB. Each version won two pairs. |
| Two concurrent sorters writing to disjoint output offsets | 17.64 s | 20.53 s | All 95 first-byte ranges qualified. Concurrent output was slower in every pair. |
| Up to four concurrent 512 KiB reads for input and spill rereads | 14.90 s | 19.26 s | Median leaf read time rose from 2.57 s to 5.26 s. |

The first prototype adapted the last-run optimization to range partitions,
retaining complete records in input order. Both versions had a 2 GiB configured
budget. The prototype reserved 1,792 MiB of it for resident records. The other
two series used the 256 MiB leaf budget. The concurrent output method follows
ELSAR's use of one output descriptor per worker and predetermined range offsets.
The read experiment adapted AMR5's reported input request size and concurrency
to buffered positioned reads on macOS. The published AMR5 used direct I/O and
two striped SSDs. Wall energy was unmeasured in these local comparisons.
[Run generation and memory management](https://sigmodrecord.org/?download_id=7499&smd_process_download=1),
[ELSAR (2022)](https://sortbenchmark.org/ELSAR2022.pdf),
[AMR5 (2023)](https://sortbenchmark.org/AMR5Sort2023.pdf).

### Apple M6 — proposed configuration for 1 TB

Build on the M6 and start with 128 ranges if it has enough free unified
memory for a 16 GiB leaf budget. Validation of this configuration on the M6 is
pending. To have someone else run it on their own 1 TB input, send them the
[M6 test kit](benchmarks/joulesort/m6-kit/README.md). It builds from source,
runs a quick check and then the 1 TB runs in stages, and packs the results to
send back.

#### Disk layout

Keep the input on an external SSD, and the output and spill files on the
internal disk. The input is only read, so it stays intact. That satisfies the
Daytona rule as well as Indy, and the same file can be reused for every run.

| Point in the run | External SSD | Internal: spills | Internal: output |
|---|---:|---:|---:|
| Start | 1 TB input | 0 | 0 |
| End of partitioning | 1 TB | 1 TB | 0 |
| Halfway through leaf sorts | 1 TB | ~0.5 TB | ~0.5 TB |
| End | 1 TB | 0 | 1 TB |

Each spill file is freed as soon as its leaf is read, so the internal disk peaks
at about 1 TB plus macOS. A 2 TB internal disk is enough. During partitioning
the internal SSD only writes, while the external SSD supplies the reads. The
external drive's power counts in every measurement: a bus-powered enclosure is
already included in the Mac's wall reading, and a self-powered one must be on
the same meter.

#### One-time setup

1. Format the external SSD as APFS. **This erases it.** Check the disk number
   first:

   ```sh
   diskutil list external                 # find it, e.g. /dev/disk4
   diskutil eraseDisk APFS JouleInput GPT disk4
   ```

2. Keep background I/O off both disks. Spotlight and Time Machine would add
   reads, writes and power to measured runs. A local snapshot would also keep
   deleted spill blocks allocated.

   ```sh
   sudo mdutil -i off /Volumes/JouleInput
   sudo tmutil disable
   tmutil listlocalsnapshots /    # delete any with tmutil deletelocalsnapshots
   ```

3. Create the output folder on the internal disk. A name ending in `.noindex`
   keeps Spotlight out:

   ```sh
   mkdir -p ~/joulesort.noindex
   ```

4. Generate the input once, and record its checksum. valsort also reports that
   the input is unsorted; only the checksum matters here:

   ```sh
   cd /Volumes/JouleInput && gensort -a 10000000000 joule-1tb.dat
   valsort joule-1tb.dat 2>&1 | grep Checksum
   ```

5. Check the link speed with a cold read. Under about 3 GB/s, the enclosure or
   cable will slow partitioning. System Information → Thunderbolt/USB shows the
   negotiated speed.

   ```sh
   diskutil unmount /Volumes/JouleInput && diskutil mount JouleInput
   dd if=/Volumes/JouleInput/joule-1tb.dat of=/dev/null bs=16m count=2000
   ```

#### Each run

Remounting the external volume drops its cached pages, so the input is read
cold without `purge`. Set `--memory-mib` from the M6's RAM, leaving room for
macOS and the sorter's other buffers; about three quarters of physical memory
is a reasonable start.

```sh
make -B CPU=native intsort                                         # once per build
rm -f ~/joulesort.noindex/sorted.dat                               # output must be new
diskutil unmount /Volumes/JouleInput && diskutil mount JouleInput  # cold input
df -h /                                                            # need > 1 TB free

./intsort joulesort --memory-mib 16384 --ranges 128 --block-mib 16 \
  --spill-buffer-mib 128 --full-sync --stats \
  /Volumes/JouleInput/joule-1tb.dat ~/joulesort.noindex/sorted.dat

valsort ~/joulesort.noindex/sorted.dat                             # checksum must match step 4
```

Do not use `benchmarks/joulesort/energy.py` at this size: it copies the input
to the internal disk before every trial. Before committing to the external
input, compare a 20 GB run with the input on an external SSD against the
input on the internal disk on the M1. Keep `--ranges 128` so only the input
location changes.

#### Tuning

The automatic worker setting uses the detected performance-core count. Use
`--threads N` to set the base worker count, `--partition-threads N` to tune
the partition worker budget (one slot for the writer), and `--gather-threads N` to tune output gathering. A writer can
overlap classification. Larger blocks expose more parallelism to both phases.
The explicit range count bins the first two ASCII key bytes into ordered ranges.
With 128 roughly equal ranges, a 1 TB ASCII input averages about 9.1 GB of
records and indexes per leaf. With less RAM, lower `--memory-mib` and omit
`--ranges` to select the fanout from the input size and budget. Oversized or
skewed ranges fall back to recursive byte partitioning.

#### Alternative: one internal disk with `--consume-input`

Without an external drive, a 2 TB internal disk cannot hold the 1 TB input,
1 TB of spills, and macOS at the same time. `--consume-input` frees input the
sorter has already read (`F_PUNCHHOLE`, APFS only) every four blocks while
partitioning, then truncates the input to 0 bytes. Spill space replaces freed
input, so the peak stays near 1 TB. When the input and scratch share a volume,
the starting space check drops to about six blocks plus 64 MiB. Inputs that fit
in one leaf never spill and are left intact. **The input is lost; regenerate it
with gensort before each run.** Generate it rather than copying a master file:
an APFS copy is a clone, and freeing it releases no space.

```sh
./intsort joulesort --consume-input --memory-mib 16384 --ranges 128 --block-mib 16 \
  --spill-buffer-mib 128 --full-sync --stats ~/joule-1tb.dat ~/joulesort.noindex/sorted.dat
```

Confirm this with the Sort Benchmark committee before relying on it. The FAQ
never allows Daytona sorts to destroy the input. Indy sorts may destroy it only
when there is not enough space for both input and output. The FAQ's example
deletes the input after phase 1 has read all of it, while this option frees
each chunk during phase 1. The FAQ also does not say whether JouleSort has Indy
and Daytona variants.

#### Space checks and run statistics

Scratch lives beside the output. Consumed partitions are reclaimed as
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

Uncached transfers skip the cache only when buffers, file offsets, and lengths
are page aligned. All I/O buffers are 16 KiB aligned. Block sizes are rounded
down to multiples of 4,096 records (400 KiB, a whole number of 16 KiB pages).
Each range's spill buffer is rounded to the nearest such multiple when it holds
at least 4,096 records. The output writer carries each leaf's unaligned tail
into the next block, so every output write except the last is aligned. Spill
buffers need `--spill-buffer-mib` of at least 0.39 MiB per range; otherwise
spills stay unaligned, and `--uncached-spills` prints a warning. `--stats`
reports `misaligned_output_writes`, `misaligned_spill_writes`, and
`input_punched_bytes`. Measurements in this README predate alignment.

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
