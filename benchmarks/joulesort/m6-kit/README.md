# JouleSort test kit for an Apple M6

Thanks for running this! The kit builds a sorting program from source on your
Mac, measures it, and packs the results into one `.tar.gz` file to send back.
It runs in stages, and you can stop after any of them.

| Stage | What it does | Time | Needs |
|---|---|---|---|
| 1. `quick` | Build and tests, disk-speed floor, sort timings, skewed-key sort, at 50 GB | about 1 hour | ~185 GB free on the internal disk |
| 2. `full` | Five timed sorts of 1 TB | several hours plus a long input generation | external SSD, 1.05 TB free internally, wall power meter |
| 3. `skewed` | One timed 1 TB skewed-key sort | about 1 hour plus input generation | another 1 TB free on the external SSD |

**What it touches:** it creates and deletes files only in `~/joulesort-m6.noindex`
and `~/joulesort-m6-results`. In stages 2–3 it also writes the input file onto the
external volume you name. It never formats or erases a disk. Your password is
asked once per stage, for `powermetrics`, which logs chip power. Set
`NO_POWER=1` to skip that.

## Before you start

1. Install the Xcode command line tools if needed: `xcode-select --install`.
2. Build `gensort` and `valsort` (the official data generator and checker).
   Download the source from https://www.ordinal.com/gensort.html, then:

   ```sh
   tar xzf gensort-*.tar.gz && cd gensort-*/ && make
   mkdir -p ~/bin && cp gensort valsort ~/bin/ && export PATH=~/bin:$PATH
   ```

   Or point the kit at them with `GENSORT=/path/to/gensort VALSORT=/path/to/valsort`.
3. Plug the Mac into power. If it's a laptop, let it charge fully first.
   Quit other apps, since anything else running skews the measurements.

## Stage 1: quick check

From the unpacked kit folder:

```sh
bash benchmarks/joulesort/m6-kit/run_m6.sh quick
```

Add a size in GB to change the default 50, for example `... quick 100`. The
Mac is kept awake while the script runs; the display may sleep. When it
finishes, send back `~/joulesort-m6-quick-<date>.tar.gz`. That's already very
useful, even if you stop there.

## Stage 2: full 1 TB runs (optional)

You need an external SSD (Thunderbolt or USB4, at least 1 TB, **it will be
erased**). You also need a wall power meter that logs at least once per second,
with its clock set correctly. Set up the SSD once:

```sh
diskutil list external                          # find the SSD, e.g. /dev/disk4
diskutil eraseDisk APFS JouleInput GPT disk4    # ERASES that disk: check the number
sudo mdutil -i off /Volumes/JouleInput          # no Spotlight indexing during runs
sudo tmutil disable                             # no Time Machine during runs
```

Plug the Mac (and the SSD, if it has its own power supply) into the wall meter,
then run:

```sh
bash benchmarks/joulesort/m6-kit/run_m6.sh full /Volumes/JouleInput
```

The first time, it generates the 1 TB input on the SSD, which takes a long
time; later runs reuse it. It asks you to start the meter, then does five
back-to-back sorts. Each sort is checked, and its output is deleted afterwards.
Don't use the Mac, and don't open the SSD in Finder, while it runs: the SSD is
unmounted and remounted before every sort.

Send back `~/joulesort-m6-full-<date>.tar.gz` **and the meter's log file**.
`runs.jsonl` in the results records each sort's start and end times, which are
used to line up the meter log.

## Stage 3: skewed keys (optional)

```sh
bash benchmarks/joulesort/m6-kit/run_m6.sh skewed /Volumes/JouleInput
```

This generates a second, skewed 1 TB input, which needs another 1 TB free on
the SSD. You can delete `/Volumes/JouleInput/joule-1tb.dat` first if stage 2 is
done. Send back the `.tar.gz` and the meter log, as before.

## If something goes wrong

The script stops at the first problem and still packs what it has; send that
file. Common causes:

- **"cannot unmount"**: close Finder windows or Terminal tabs that are inside
  the SSD's folder.
- **Not enough free space**: the script checks before it starts and says how
  much it needs.
- **Spotlight or Time Machine warnings**: run the `mdutil` and `tmutil`
  commands above.

Afterwards, `~/joulesort-m6.noindex` and `~/joulesort-m6-results` can be
deleted, and the SSD reformatted.
