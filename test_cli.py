"""Independent integer and record oracles and failure-path checks (stdlib only)."""
import pathlib
import random
import subprocess
import sys
import tempfile

binary = str(pathlib.Path(sys.argv[1]).resolve())
rng = random.Random(42)


def run(*args, ok=True):
    result = subprocess.run([binary, *map(str, args)], capture_output=True)
    assert (result.returncode == 0) == ok, (args, result.stderr.decode())
    return result


with tempfile.TemporaryDirectory() as directory:
    root = pathlib.Path(directory)
    source, output = root / "input", root / "output"
    for bits in (8, 16, 32, 64):
        width = bits // 8
        for signed in (False, True):
            low = -(1 << (bits - 1)) if signed else 0
            high = (1 << (bits - int(signed))) - 1
            # Cross the bucket-sort threshold and leave a non-vector-sized tail.
            values = [low, high, 0, 1] + [rng.randint(low, high) for _ in range(262147)]
            for endian in ("little", "big"):
                flags = ["--bits", bits, "--threads", 2]
                if signed:
                    flags += ["--signed"]
                if endian == "big":
                    flags += ["--big-endian"]
                raw = b"".join(v.to_bytes(width, endian, signed=signed) for v in values)
                expected = b"".join(v.to_bytes(width, endian, signed=signed) for v in sorted(values))
                source.write_bytes(raw)
                run("sort", *flags, source, output)
                assert output.read_bytes() == expected, (bits, signed, endian)
                run("sort", *flags, source, source)
                assert source.read_bytes() == expected, "in-place path replacement failed"
    source.write_bytes(b"")
    run("sort", source, output)
    assert output.read_bytes() == b""
    source.write_bytes(b"\x01")
    output.write_bytes(b"keep existing output")
    run("sort", "--bits", 32, source, output, ok=False)
    assert output.read_bytes() == b"keep existing output"
    run("sort", root / "missing", output, ok=False)
    run("sort", "--bits", 8, source, root / "missing" / "output", ok=False)
    run("sort", "--bits", 8, source, root, ok=False)
    assert not list(root.glob("*.tmp.*")), "temporary output leaked"
    for args in [[], ["sort"], ["sort", "--bits", "24"],
                 ["bench", "--count", "-1"], ["bench", "--count", "0"],
                 ["bench", "--threads", "257"], ["bench", "--threads", "4294967297"],
                 ["bench", "--repeats", "101"], ["bench", "--bits"],
                 ["bench", "--big-endian"], ["bench", "--unknown"]]:
        run(*args, ok=False)
    run("--help")
    run("bench", "--count", 1001, "--bits", 32, "--signed", "--repeats", 1)

with tempfile.TemporaryDirectory() as directory:
    root = pathlib.Path(directory)
    source, output = root / "input", root / "output"
    # Fill every first-byte bucket, force a recursive spill through a shared
    # prefix, and include an oversized bucket whose keys are all identical.
    keys = [bytes([i]) + rng.randbytes(9) for i in range(256) for _ in range(40)]
    keys += [b"common!!" + rng.randbytes(2) for _ in range(15_000)]
    keys += [b"duplicate!"] * 10_000
    # Exercise tie restoration after a radix scatter mixes two large groups.
    keys += [b"duplicate?"] * 1024
    rng.shuffle(keys)
    records = [key + i.to_bytes(8, "big") + rng.randbytes(82)
               for i, key in enumerate(keys)]
    raw = b"".join(records)
    source.write_bytes(raw)
    expected = b"".join(sorted(records, key=lambda record: record[:10]))
    for budget, extra in ((1, []), (8, []), (1, ["--ranges", 129])):
        result = run("joulesort", "--threads", 2, "--memory-mib", budget, "--block-mib", 1,
                     "--spill-buffer-mib", 1, "--partition-threads", 2, "--gather-threads", 1,
                     "--stats", *extra, source, output)
        assert (b"max_partition_depth=0 " in result.stderr) == (budget == 8)
        assert output.read_bytes() == expected
        assert source.read_bytes() == raw
        run("joulesort", source, output, ok=False)
        assert output.read_bytes() == expected
        output.unlink()
    run("joulesort", source, source, ok=False)
    assert source.read_bytes() == raw
    source.write_bytes(b"partial")
    run("joulesort", source, output, ok=False)
    assert not output.exists()
    run("joulesort", "--memory-mib", 0, source, output, ok=False)
    run("joulesort", "--bits", 64, source, output, ok=False)
    source.write_bytes(b"")
    run("joulesort", source, root / "missing" / "output", ok=False)
    run("joulesort", source, output)
    assert output.read_bytes() == b""
    assert not list(root.glob(".joulesort.*")), "JouleSort scratch leaked"

print("All CLI tests passed.")
