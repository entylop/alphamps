# JouleSort test kit for an Apple M6

Thanks for running this! The kit builds a sorting program on your Mac, times it
on your 1 TB gensort file, and packs the results into one file to send back.
It never changes your input file.

## Before you start

- Xcode command line tools: `xcode-select --install` (skip this if `clang++` already works).
- `valsort` from the gensort package you used to make the input, on your PATH.
  Or put `VALSORT=/path/to/valsort` in front of the commands below.
- The Mac on AC power, fully charged, with other apps closed.
- About 1.05 TB free on the internal disk.

Each command asks for your password once. It's for `powermetrics`, which logs
chip power. In the commands below, replace `/path/to/input.dat` with your 1 TB
file.

## 1. Quick check (about 1 hour)

```sh
bash benchmarks/joulesort/m6-kit/run_m6.sh quick /path/to/input.dat
```

This tests on a copy of the first 50 GB of your file. It needs about 185 GB
free.

## 2. Full runs (a few hours)

Plug the Mac into a wall power meter that logs at least once a second; if the
input is on an external drive with its own power supply, plug that in too.
Then:

```sh
bash benchmarks/joulesort/m6-kit/run_m6.sh full /path/to/input.dat
```

Start the meter when the script asks. It then sorts the whole file five times.
Leave the Mac alone until it finishes. If the input is on an external drive,
the drive is unmounted and remounted before each sort, so close any Finder
windows open on it.

To try extra `intsort` flags, put them in `JOULE_EXTRA_FLAGS` before the
`bash` command. The I/O pipeline is on by default; for example,
`JOULE_EXTRA_FLAGS="--spill-writers 1 --no-reuse-leaf-buffers --no-async-output --cached-spills --cached-output"`
reproduces the first M6 runs. The flags are printed at the start of the run.

## 3. Optional: skewed keys

If `gensort` is on your PATH, this makes a skewed 1 TB input at the path you
give (it needs 1 TB free there), then sorts it once:

```sh
bash benchmarks/joulesort/m6-kit/run_m6.sh skewed /path/to/skewed.dat
```

## Send back

Each step prints the name of a `~/joulesort-m6-*.tar.gz` file at the end,
even if something failed. Send those files, plus the meter's log from steps 2
and 3.

Afterwards you can delete `~/joulesort-m6.noindex` and `~/joulesort-m6-results`.
