# Building gensort and valsort on macOS

The [gensort 1.5 sources](https://www.ordinal.com/gensort.html) assume Linux and
do not build on macOS as shipped:

| Error | Cause | Fix applied by `build.sh` |
| --- | --- | --- |
| `use of undeclared identifier 'O_DIRECT'` in `sump.c` | macOS has no `O_DIRECT` | Define it as 0, so files open without the direct-I/O hint |
| `incompatible integer to pointer conversion` at `strerror_r` in `sump.c` | macOS `strerror_r` returns `int`, not a string | Call it, then return the message buffer |
| `ld: library 'rt' not found` | `librt` is Linux-only | Remove `-lrt` from the Makefile |

Download `gensort-1.5.tar.gz` from the page above, then:

```sh
benchmarks/joulesort/gensort-macos/build.sh ~/Downloads/gensort-1.5.tar.gz
```

You can also pass an already extracted `gensort-1.5` directory. The edits are
safe to apply more than once, so a directory you already patched by hand works.
The script builds `gensort` and `valsort` in that directory and runs a
1,000-record self-check. Copy them to a directory on your `PATH`, for example
`/usr/local/bin`.

The upstream sources are not included in this repository; only the build fixes are.
