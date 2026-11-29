# Reproducing the JouleSort comparisons on Apple silicon

Use a Git checkout, Apple Command Line Tools, Python 3.9+, and the official
`gensort` and `valsort` executables. The runner reconstructs commit
`cd3f08587ff256c2bf3ed22c210eb3ecf53e95d1` with `git show`, applies each
standalone prototype patch in a temporary directory, and compiles with
`clang++ -O3 -mcpu=native` on the machine under test. A shallow clone must
contain that commit (`git fetch --unshallow` if needed).

## Run a comparison

For the original 10 GB sample, generate the input once on the target machine.
This command needs a fresh input path. The checksum below is for this exact
ASCII gensort sequence starting at record zero.

```sh
gensort -a -c 100000000 joule-100m-input.dat
python3 benchmarks/joulesort/compare.py retain joule-100m-input.dat \
  --checksum 2faf0ab746e89a8 > retain-m6.jsonl
```

Run from the repository root. Choose a fresh log filename for each invocation.
Use `--valsort /path/to/valsort` if it is outside your PATH. Substitute
`lanes`, `reads`, `pipeline`, or `matched` for `retain` to run the other
comparisons. Build and input preparation happen outside each timed interval.

| Suite | Comparison | Default rounds |
| --- | --- | ---: |
| retain | Keep 1,792 MiB of range prefixes resident within a 2 GiB total sort budget | 4 |
| lanes | Write two sorted leaf ranges concurrently at predetermined output offsets | 4 |
| reads | Issue up to four concurrent 512 KiB positioned reads | 4 |
| pipeline | Compare the baseline, direct scatter, ordered three-block queue, and one-leaf prefetch | 4 |
| matched | Compare baseline with direct scatter using 288 MiB of write buffers to match observed write sizes | 2 |

One round runs every member of a suite once. Default settings reproduce the M1
configuration and trial order. Use `--threads`, `--memory-mib`, `--retain-mib`,
`--block-mib`, `--spill-buffer-mib`, and `--ranges` to explore the M6.
The retention reserve must leave room for leaves. For `lanes`, check that
`parallel_leaf_ranges` is positive on candidate runs. Larger leaves can trigger
the serial fallback. For external comparisons, check `max_partition_depth` and
`spill_bytes` to confirm that you exercised the intended disk path.

## Cold inputs, storage, and results

The runner makes a new copy of the source using macOS `F_NOCACHE` and verifies
zero resident pages with `mincore` before every launch. It requires a successful
`F_FULLFSYNC`, validates key order with valsort, and compares the record count
and checksum before emitting a JSON line. Each line includes flags, elapsed
seconds, peak process RSS in MiB, and sorter statistics. Compare medians within
each suite. A JouleSort energy measurement also requires a synchronized wall meter.

By default temporary files use the system temp directory. Use
`--input-work-dir /Volumes/ColdInput` and `--output-dir /Volumes/Work` to choose
existing directories on the storage devices being tested. **In addition to the
original input**, the input work volume needs space for a complete cold copy.
The output work volume must accommodate the sorted file and the scratch peak.
For a 1 TB input, plan for more than 1 TB free on each of those two work volumes;
recursive spills can require additional output-volume space. If both work
directories share a volume, their requirements add together. The harness removes
its temporary input, output, scratch, and builds after successful runs.

The [M1 Pro raw measurements](m1-results/) are grouped by suite. They use the
original harness schema. For the 1 TB trial supply the actual checksum printed
by `gensort -a -c 10000000000` when generating that input.
