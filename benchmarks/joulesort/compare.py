"""Build and run the archived JouleSort comparisons on macOS."""
import argparse
import ctypes
import fcntl
import json
import mmap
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
BASE = "cd3f08587ff256c2bf3ed22c210eb3ecf53e95d1"
SOURCES = ("main.cpp", "joulesort.cpp", "joulesort.h", "radix_sort.h")
PIPELINE = [
    ("base", "direct", "prefetch", "queue"),
    ("direct", "queue", "base", "prefetch"),
    ("queue", "prefetch", "direct", "base"),
    ("prefetch", "base", "queue", "direct"),
]


def build(folder, name):
    for source in SOURCES:
        data = subprocess.check_output(["git", "show", f"{BASE}:{source}"], cwd=ROOT)
        (folder / source).write_bytes(data)
    if name != "base":
        subprocess.run(["patch", "-s", "-p1", "-i", HERE / "patches" / f"{name}.patch"],
                       cwd=folder, check=True)
    binary = folder / "sort"
    subprocess.run(["clang++", "-O3", "-std=c++20", "-mcpu=native", "-pthread",
                    "main.cpp", "joulesort.cpp", "-o", binary], cwd=folder, check=True)
    return binary


def cold_copy(source, target):
    with source.open("rb") as src, target.open("xb") as dst:
        fcntl.fcntl(dst.fileno(), fcntl.F_NOCACHE, 1)
        shutil.copyfileobj(src, dst, length=4 * 1024**2)
        dst.flush()
        os.fsync(dst.fileno())
    with target.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_COPY) as mapping:
        pages = (len(mapping) + mmap.PAGESIZE - 1) // mmap.PAGESIZE
        residency = (ctypes.c_ubyte * pages)()
        address = ctypes.addressof(ctypes.c_char.from_buffer(mapping))
        libc = ctypes.CDLL(None, use_errno=True)
        if libc.mincore(ctypes.c_void_p(address), ctypes.c_size_t(len(mapping)), residency):
            raise OSError(ctypes.get_errno(), "mincore failed")
        if any(value & 1 for value in residency):
            raise RuntimeError("input copy has resident pages before the sort")


def trial(args, binary, name, round_number):
    with tempfile.TemporaryDirectory(dir=args.input_work_dir) as srcdir, \
            tempfile.TemporaryDirectory(dir=args.output_dir) as outdir:
        inp, out = Path(srcdir) / "input", Path(outdir) / "sorted"
        cold_copy(args.input, inp)
        buf = 288 if args.suite == "matched" and name == "direct" else args.spill_buffer_mib
        flags = ["--threads", str(args.threads), "--memory-mib", str(args.memory_mib),
                 "--block-mib", str(args.block_mib), "--spill-buffer-mib", str(buf),
                 "--full-sync", "--stats"]
        if name == "retain":
            flags += ["--retain-mib", str(args.retain_mib)]
        elif name == "reads":
            flags += ["--read-lanes", "4"]
        elif name == "lanes":
            flags += ["--leaf-lanes", "2"]
        if args.ranges:
            flags += ["--ranges", str(args.ranges)]
        with tempfile.TemporaryFile(mode="w+") as stderr:
            start = time.monotonic()
            proc = subprocess.Popen([binary, "joulesort", *flags, inp, out], stderr=stderr)
            _, status, usage = os.wait4(proc.pid, 0)
            elapsed = time.monotonic() - start
            proc.returncode = os.waitstatus_to_exitcode(status)
            stderr.seek(0)
            report = stderr.read()
        if proc.returncode or "F_FULLFSYNC succeeded" not in report:
            raise RuntimeError(report)
        validation = subprocess.run([args.valsort, out], capture_output=True, text=True)
        result = validation.stdout + validation.stderr
        checksum = re.search(r"Checksum:\s*([0-9a-fA-F]+)\b", result)
        records = re.search(r"Records:\s*(\d+)", result)
        if (validation.returncode or not checksum or not records or
                int(checksum[1], 16) != int(args.checksum, 16) or
                int(records[1]) * 100 != inp.stat().st_size):
            raise RuntimeError("valsort verification failed: " + result)
        stats = dict(re.findall(r"(\w+)=([\d.e+-]+)", report))
        print(json.dumps(dict(suite=args.suite, round=round_number, name=name, flags=flags,
                              seconds=elapsed, rss_mib=usage.ru_maxrss / 1048576,
                              records=int(records[1]), checksum=checksum[1], **stats)), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("suite", choices=["retain", "lanes", "reads", "pipeline", "matched"])
    parser.add_argument("input", type=Path)
    parser.add_argument("--checksum", required=True, help="hex checksum from gensort -c")
    parser.add_argument("--valsort", default="valsort")
    parser.add_argument("--input-work-dir", type=Path, help="volume for a fresh cold copy")
    parser.add_argument("--output-dir", type=Path, help="volume for sorted output and spills")
    parser.add_argument("--rounds", type=int)
    parser.add_argument("--threads", type=int, default=6)
    parser.add_argument("--memory-mib", type=int)
    parser.add_argument("--retain-mib", type=int, default=1792)
    parser.add_argument("--block-mib", type=int, default=8)
    parser.add_argument("--spill-buffer-mib", type=int, default=128)
    parser.add_argument("--ranges", type=int)
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("the cold-input and full-flush comparisons require macOS")
    if args.input.stat().st_size == 0 or args.input.stat().st_size % 100:
        parser.error("input must contain complete 100-byte records")
    if not re.fullmatch(r"[0-9a-fA-F]+", args.checksum) or not shutil.which(args.valsort):
        parser.error("supply a hexadecimal input checksum and an executable valsort")
    if args.memory_mib is None:
        args.memory_mib = 2048 if args.suite == "retain" else 256
    if args.rounds is None:
        args.rounds = 2 if args.suite == "matched" else 4
    if args.rounds < 1 or (args.suite == "retain" and not 0 < args.retain_mib < args.memory_mib):
        parser.error("use positive rounds and keep the retention reserve below the memory budget")
    if args.suite == "pipeline":
        order = PIPELINE
    else:
        variant = "direct" if args.suite == "matched" else args.suite
        pair = ("base", variant) if args.suite != "matched" else (variant, "base")
        order = [pair, pair[::-1], pair[::-1], pair]
    with tempfile.TemporaryDirectory() as tmp:
        binaries = {}
        for name in order[0]:
            # Each literature prototype was timed against its own disabled-feature path.
            src = args.suite if args.suite in ("retain", "lanes", "reads") else name
            folder = Path(tmp) / src
            if not folder.exists():
                folder.mkdir()
                build(folder, src)
            binaries[name] = folder / "sort"
        for index in range(args.rounds):
            for name in order[index % len(order)]:
                trial(args, binaries[name], name, index + 1)


if __name__ == "__main__":
    main()
