# compiler-rt builtins

The compiler runtime helpers come from a subset of LLVM compiler-rt provided in
this directory.

- Upstream: https://github.com/llvm/llvm-project, `compiler-rt/lib/builtins/`
- Tag: `llvmorg-23.1.6` (commit `5b10d2d74929eae78912771222c9855af97496f4`)
- Licence: Apache-2.0 WITH LLVM-exception, see `LICENSE.TXT`

The files under `builtins/` are unmodified copies. Do not edit them; update by
copying from a newer tag and changing the tag and commit above.

| File | Provides |
|---|---|
| `udivdi3.c`, `umoddi3.c` | `__udivdi3`, `__umoddi3` |
| `divdi3.c`, `moddi3.c`, `udivmoddi4.c` | `__divdi3`, `__moddi3`, `__udivmoddi4` |
| `ashldi3.c`, `lshrdi3.c`, `ashrdi3.c` | `__ashldi3`, `__lshrdi3`, `__ashrdi3` |
| `int_*.h`, `int_div_impl.inc` | shared support headers |

## Adding a builtin

If the link fails with an undefined reference to a `__xxx` helper:

1. Copy the file that defines it (usually `xxx.c`) from the same upstream tag
   into `builtins/`, together with any header it includes that is not here yet.
2. Add it to `compiler_rt_sources` in the top-level `meson.build` and to the
   table above.
