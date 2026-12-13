"""Time and energy comparisons of the working-tree JouleSort on macOS.

Unlike compare.py, which rebuilds archived prototypes, this builds the current
checkout. Every trial sorts a fresh cold copy of the input, and sorted outputs
are checked with valsort against the gensort checksum.

Suites
  uncached  default cached I/O vs. --uncached-input/-spills/-output (ABBA order)
  roofline  copy-only storage floor (cached and uncached) plus the uncached sort
  base      the default cached sort alone (for example on a skewed input)

Energy (optional): start powermetrics in another terminal before the harness,
for example

  sudo powermetrics --samplers cpu_power -i 1000 -o ~/pm.txt

and pass --powermetrics-log ~/pm.txt. Each result line then gains cpu_energy_j
and cpu_mean_w, integrated from "Combined Power (CPU + GPU + ANE)" samples that
overlap the run. This covers the SoC only: SSD, memory and power-supply losses
are excluded, so use it for comparisons and a wall meter for JouleSort numbers.
"""
import argparse
import datetime
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE))
from compare import cold_copy  # noqa: E402

UNCACHED = ["--uncached-input", "--uncached-spills", "--uncached-output"]
SAMPLE = re.compile(r"\*\*\* Sampled system activity \((.+?)\) \(([\d.]+)ms elapsed\)")
POWER = re.compile(r"Combined Power \(CPU \+ GPU \+ ANE\):\s*([\d.]+)\s*mW")


def build(tmp):
    binary, roofline = tmp / "intsort", tmp / "roofline"
    flags = ["clang++", "-O3", "-std=c++20", "-mcpu=native", "-pthread"]
    subprocess.run([*flags, f"-I{ROOT}", ROOT / "main.cpp", ROOT / "joulesort.cpp", "-o", binary], check=True)
    subprocess.run([*flags, HERE / "roofline.cpp", "-o", roofline], check=True)
    return binary, roofline


def power_samples(log):
    """Yield (start, end, watts) intervals from a powermetrics text log."""
    if not log or not log.exists():
        return []
    samples, end, elapsed = [], None, None
    for line in log.read_text(errors="replace").splitlines():
        header = SAMPLE.search(line)
        if header:
            end = datetime.datetime.strptime(header[1], "%a %b %d %H:%M:%S %Y %z").timestamp()
            elapsed = float(header[2]) / 1000
            continue
        power = POWER.search(line)
        if power and end is not None:
            samples.append((end - elapsed, end, float(power[1]) / 1000))
            end = None
    return samples


def energy(log, start, stop):
    """Joules from samples overlapping [start, stop], or None if not covered."""
    samples = power_samples(log)
    joules = covered = 0.0
    for begin, end, watts in samples:
        overlap = min(end, stop) - max(begin, start)
        if overlap > 0:
            joules += watts * overlap
            covered += overlap
    if covered < 0.9 * (stop - start):
        return None
    return joules * (stop - start) / covered


def run(command, args, start_wall):
    with tempfile.TemporaryFile(mode="w+") as stderr:
        start = time.monotonic()
        proc = subprocess.Popen(command, stderr=stderr)
        _, status, usage = os.wait4(proc.pid, 0)
        elapsed = time.monotonic() - start
        stderr.seek(0)
        report = stderr.read()
    if os.waitstatus_to_exitcode(status):
        raise RuntimeError(report)
    result = dict(seconds=elapsed, rss_mib=usage.ru_maxrss / 1048576,
                  **dict(re.findall(r"(\w+)=([\d.e+-]+)", report)))
    if args.powermetrics_log:
        time.sleep(args.power_settle)  # Let powermetrics write the samples covering the run.
        joules = energy(args.powermetrics_log, start_wall, start_wall + elapsed)
        result["cpu_energy_j"] = joules
        result["cpu_mean_w"] = joules / elapsed if joules is not None else None
    return result, report


def trial(args, binaries, suite, name, round_number):
    intsort, roofline = binaries
    # Spotlight skips ".noindex" folders; indexing would read the fresh copy
    # into the cache and add I/O to the measured run.
    with tempfile.TemporaryDirectory(dir=args.input_work_dir, suffix=".noindex") as srcdir, \
            tempfile.TemporaryDirectory(dir=args.output_dir, suffix=".noindex") as outdir:
        inp, out = Path(srcdir) / "input", Path(outdir) / "sorted"
        cold_copy(args.input, inp)
        if name.startswith("roofline"):
            flags = ["--files", str(args.ranges), "--chunk-kib", str(args.roofline_chunk_kib),
                     "--block-mib", str(args.block_mib)]
            if name.endswith("uncached"):
                flags.append("--uncached")
            result, _ = run([roofline, *flags, inp, outdir], args, time.time())
        else:
            flags = ["--threads", str(args.threads), "--memory-mib", str(args.memory_mib),
                     "--ranges", str(args.ranges), "--block-mib", str(args.block_mib),
                     "--spill-buffer-mib", str(args.spill_buffer_mib), "--full-sync", "--stats"]
            if name == "uncached":
                flags += UNCACHED
            result, report = run([intsort, "joulesort", *flags, inp, out], args, time.time())
            if "F_FULLFSYNC succeeded" not in report:
                raise RuntimeError(report)
            check = subprocess.run([args.valsort, out], capture_output=True, text=True)
            text = check.stdout + check.stderr
            checksum = re.search(r"Checksum:\s*([0-9a-fA-F]+)\b", text)
            records = re.search(r"Records:\s*(\d+)", text)
            if (check.returncode or not checksum or not records or
                    int(checksum[1], 16) != int(args.checksum, 16) or
                    int(records[1]) * 100 != inp.stat().st_size):
                raise RuntimeError("valsort verification failed: " + text)
        line = dict(suite=suite, round=round_number, name=name, flags=flags, **result)
        print(json.dumps(line), flush=True)
        return line


def summarize(lines):
    by_name = {}
    for line in lines:
        by_name.setdefault(line["name"], []).append(line)
    def median(values):
        values = sorted(values)
        mid = len(values) // 2
        return values[mid] if len(values) % 2 else (values[mid - 1] + values[mid]) / 2
    for name, rows in by_name.items():
        secs = [r["seconds"] for r in rows]
        joules = [r["cpu_energy_j"] for r in rows if r.get("cpu_energy_j") is not None]
        text = f"{name:>18}: n={len(rows)} median {median(secs):.2f} s (range {min(secs):.2f}-{max(secs):.2f})"
        if joules:
            text += f", SoC {median(joules):.0f} J"
        print(text, file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("suite", choices=["uncached", "roofline", "base"])
    parser.add_argument("input", type=Path)
    parser.add_argument("--checksum", required=True, help="hex checksum from gensort -c")
    parser.add_argument("--valsort", default="valsort")
    parser.add_argument("--input-work-dir", type=Path)
    parser.add_argument("--output-dir", type=Path)
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--threads", type=int, default=6)
    parser.add_argument("--memory-mib", type=int, default=2048)
    parser.add_argument("--ranges", type=int, default=128)
    parser.add_argument("--block-mib", type=int, default=8)
    parser.add_argument("--spill-buffer-mib", type=int, default=128)
    parser.add_argument("--roofline-chunk-kib", type=int, default=1024,
                        help="spill write size for the roofline (default: 1024)")
    parser.add_argument("--powermetrics-log", type=Path)
    parser.add_argument("--power-settle", type=float, default=2.5)
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("cold inputs and F_FULLFSYNC require macOS")
    size = args.input.stat().st_size
    if size == 0 or size % 100:
        parser.error("input must contain complete 100-byte records")
    if not re.fullmatch(r"[0-9a-fA-F]+", args.checksum) or not shutil.which(args.valsort):
        parser.error("supply a hexadecimal input checksum and an executable valsort")
    if args.powermetrics_log and not args.powermetrics_log.exists():
        parser.error("start powermetrics first; its log file does not exist yet")
    names = {"uncached": ("base", "uncached"), "base": ("base",),
             "roofline": ("roofline-cached", "roofline-uncached", "uncached")}[args.suite]
    orders = [names, names[::-1], names[::-1], names]
    lines = []
    with tempfile.TemporaryDirectory() as tmp:
        binaries = build(Path(tmp))
        for index in range(args.rounds):
            for name in orders[index % len(orders)]:
                lines.append(trial(args, binaries, args.suite, name, index + 1))
    summarize(lines)


if __name__ == "__main__":
    main()
