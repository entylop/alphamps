# gensort and valsort for macOS

`src/gensort-1.5` holds the [gensort 1.5 sources](https://www.ordinal.com/gensort.html)
from Ordinal Technology, distributed under the GNU General Public License
version 2 (`src/gensort-1.5/gpl-2.0.txt`). They are modified to build on macOS.

Build them, run a self-check, and optionally install them:

```sh
benchmarks/joulesort/gensort-macos/build.sh             # build in place
benchmarks/joulesort/gensort-macos/build.sh /usr/local/bin   # and install
```

## Changes from the upstream 1.5 release

| File | Upstream problem on macOS | Change |
| --- | --- | --- |
| `sump.c` | `O_DIRECT` is undefined | Define it as 0 when missing, so files open without the direct-I/O hint |
| `sump.c` | `strerror_r` returns `int`, not a string | `get_error_msg()` uses the macOS form on `__APPLE__` and the original elsewhere |
| `sump.c` | Three error messages pass the `strerror_r` result to `%s` | Use `get_error_msg()` instead; on macOS these error paths would otherwise crash |
| `sump.c` | `sp_start failed: SP_MEM_ALLOC_ERROR`: macOS cannot `mmap` `/dev/zero` | Allocate buffers with an anonymous `mmap` (`MAP_ANON`) on `__APPLE__` |
| `Makefile` | `ld: library 'rt' not found` | Remove `-lrt`; on macOS those functions are in libc |

The modified files carry a notice at the top. The sources still build on Linux.
