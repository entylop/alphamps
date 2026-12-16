"""Independent integer and record oracles and failure-path checks (stdlib only)."""
import pathlib
import random
import resource
import subprocess
import sys
import tempfile

binary = str(pathlib.Path(sys.argv[1]).resolve())
rng = random.Random(42)


def run(*args, ok=True, **kwargs):
    result = subprocess.run([binary, *map(str, args)], capture_output=True, **kwargs)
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
    def limit_descriptors():
        soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
        limited = 64 if soft == resource.RLIM_INFINITY else min(soft, 64)
        resource.setrlimit(resource.RLIMIT_NOFILE, (limited, hard))

    for budget, extra in ((1, []), (8, []), (1, ["--ranges", 129])):
        options = {}
        if extra:
            options["preexec_fn"] = limit_descriptors
            if sys.platform == "darwin":
                extra += ["--uncached-input", "--uncached-spills", "--uncached-output", "--full-sync"]
        result = run("joulesort", "--threads", 2, "--memory-mib", budget, "--block-mib", 1,
                     "--spill-buffer-mib", 1, "--partition-threads", 2, "--gather-threads", 1,
                     "--stats", *extra, source, output, **options)
        fields = dict(token.split("=", 1) for token in result.stderr.decode().split() if "=" in token)
        writes = int(fields["spill_writes"])
        assert (writes == 0) == (budget == 8)
        assert int(fields["mean_spill_write_bytes"]) == (int(fields["spill_bytes"]) // writes if writes else 0)
        assert (int(fields["max_partition_depth"]) == 0) == (budget == 8)
        # Leaf boundaries are carried over so output writes stay 16 KiB aligned.
        assert int(fields["misaligned_output_writes"]) == 0
        assert int(fields["input_punched_bytes"]) == 0
        if extra:
            assert int(fields["spill_append_reopens"]) > 0
            if sys.platform == "darwin":
                assert b"F_FULLFSYNC succeeded" in result.stderr
        assert output.read_bytes() == expected
        assert source.read_bytes() == raw
        run("joulesort", source, output, ok=False)
        assert output.read_bytes() == expected
        output.unlink()

    # The opt-in pipeline features must not change the output, including on the
    # recursive-spill and oversized-bucket paths above.
    for extra in (["--reuse-leaf-buffers"], ["--spill-writers", 3], ["--prefetch-leaves"],
                  ["--async-output"],
                  ["--spill-writers", 4, "--prefetch-leaves", "--async-output"],
                  # The behavior before the pipeline became the default.
                  ["--spill-writers", 1, "--no-reuse-leaf-buffers", "--no-async-output",
                   "--cached-spills", "--cached-output"],
                  ["--no-prefetch-leaves"],
                  # I/O helper threads at a lower scheduling class (macOS only; the
                  # thread layout changes everywhere, including one spill writer).
                  ["--io-qos", "utility", "--spill-writers", 1],
                  ["--io-qos", "background", "--spill-writers", 3]):
        for budget in (1, 8):
            result = run("joulesort", "--threads", 2, "--memory-mib", budget, "--block-mib", 1,
                         "--spill-buffer-mib", 1, "--stats", *extra, source, output)
            fields = dict(token.split("=", 1) for token in result.stderr.decode().split() if "=" in token)
            assert output.read_bytes() == expected, extra
            assert int(fields["misaligned_output_writes"]) == 0
            assert float(fields["output_io_s"]) >= 0
            output.unlink()
    # Spill writers share the descriptor budget; reopened appends must still work.
    result = run("joulesort", "--threads", 2, "--memory-mib", 1, "--block-mib", 1,
                 "--spill-buffer-mib", 1, "--ranges", 129, "--spill-writers", 3,
                 "--prefetch-leaves", "--async-output", "--stats", source, output,
                 preexec_fn=limit_descriptors)
    fields = dict(token.split("=", 1) for token in result.stderr.decode().split() if "=" in token)
    assert output.read_bytes() == expected
    assert int(fields["spill_append_reopens"]) > 0
    output.unlink()

    # gensort -a style keys: range partitions span one or two first bytes, so
    # leaves must widen the first digit to keep workers busy.
    printable = [bytes(rng.randrange(32, 127) for _ in range(10)) for _ in range(60_000)]
    printable += [b"zz" + bytes(rng.randrange(32, 127) for _ in range(8))] * 3
    printable_records = [key + i.to_bytes(8, "big") + rng.randbytes(82)
                         for i, key in enumerate(printable)]
    printable_source = root / "printable"
    printable_source.write_bytes(b"".join(printable_records))
    printable_expected = b"".join(sorted(printable_records, key=lambda record: record[:10]))
    for extra in ([], ["--no-prefetch-leaves"], ["--threads", 1]):
        result = run("joulesort", "--threads", 4, "--memory-mib", 1, "--ranges", 32,
                     "--block-mib", 1, "--spill-buffer-mib", 2, "--stats", *extra,
                     printable_source, output)
        fields = dict(token.split("=", 1) for token in result.stderr.decode().split() if "=" in token)
        assert output.read_bytes() == printable_expected, extra
        assert int(fields["leaves"]) > 0
        if not extra:
            assert int(fields["prefetched_leaves"]) > 0
        output.unlink()
    # A leaf large enough for two workers whose keys use two first-byte values,
    # like a 1 TB range partition, must take the two-byte first digit.
    narrow = [bytes([rng.choice((65, 66))]) + rng.randbytes(9) for _ in range(70_000)]
    narrow += [narrow[5]] * 50
    narrow_records = [key + i.to_bytes(8, "big") + rng.randbytes(82) for i, key in enumerate(narrow)]
    narrow_source = root / "narrow"
    narrow_source.write_bytes(b"".join(narrow_records))
    narrow_expected = b"".join(sorted(narrow_records, key=lambda record: record[:10]))
    for threads, wide in ((4, True), (1, False)):
        result = run("joulesort", "--threads", threads, "--memory-mib", 16, "--block-mib", 1,
                     "--stats", narrow_source, output)
        fields = dict(token.split("=", 1) for token in result.stderr.decode().split() if "=" in token)
        assert output.read_bytes() == narrow_expected
        assert (int(fields["wide_leaves"]) > 0) == wide
        output.unlink()

    # --temp-dir puts spill files elsewhere (on another filesystem when /dev/shm
    # exists) and removes them afterwards; the output is unchanged.
    spill_dirs = [root / "spills"]
    if pathlib.Path("/dev/shm").is_dir():
        spill_dirs.append(pathlib.Path(tempfile.mkdtemp(dir="/dev/shm")))
    for spill_dir in spill_dirs:
        spill_dir.mkdir(exist_ok=True)
        result = run("joulesort", "--threads", 2, "--memory-mib", 1, "--block-mib", 1,
                     "--spill-buffer-mib", 1, "--stats", "--temp-dir", spill_dir, source, output)
        fields = dict(token.split("=", 1) for token in result.stderr.decode().split() if "=" in token)
        assert output.read_bytes() == expected
        assert int(fields["spill_bytes"]) > 0
        assert not any(spill_dir.iterdir())
        assert not any(p.name.startswith(".joulesort.") for p in output.parent.iterdir())
        output.unlink()
        if spill_dir != root / "spills":
            spill_dir.rmdir()
    failed = subprocess.run([binary, "joulesort", "--temp-dir", str(root / "missing"), str(source), str(output)],
                            capture_output=True)
    assert failed.returncode != 0 and b"missing" in failed.stderr and not output.exists()

    # --consume-input frees the input while spilling and leaves it empty.
    consumed = root / "consumed"
    consumed.write_bytes(raw)
    result = run("joulesort", "--threads", 2, "--memory-mib", 1, "--block-mib", 1,
                 "--spill-buffer-mib", 1, "--stats", "--consume-input", consumed, output)
    fields = dict(token.split("=", 1) for token in result.stderr.decode().split() if "=" in token)
    assert output.read_bytes() == expected
    assert consumed.stat().st_size == 0
    assert int(fields["input_punched_bytes"]) == len(raw)
    assert int(fields["misaligned_output_writes"]) == 0
    assert b"Consumed input" in result.stderr
    output.unlink()
    # Without a spill nothing needs freeing, so the input is kept.
    consumed.write_bytes(raw)
    run("joulesort", "--memory-mib", 8, "--consume-input", consumed, output)
    assert output.read_bytes() == expected
    assert consumed.read_bytes() == raw
    output.unlink()
    consumed.unlink()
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
