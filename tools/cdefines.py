# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
#
# Read the #defines of a C header for python scripts to understand

import os
import re
import sys

_DEFINE_RE = re.compile(
    r"^\s*#\s*define\s+(\w+)\s+"
    r"(?:(0[xX][0-9a-fA-F]+|\d+)[uUlL]*|BIT\(\s*(\d+)\s*\))"
    r"\s*(?:/\*.*|//.*)?$")


def read_defines(path: str) -> dict:
    """name -> value for every '#define NAME <integer literal>' and
    '#define NAME BIT(<bit>)' in a C header."""
    try:
        with open(path) as f:
            return {m[1]: int(m[2], 0) if m[2] else 1 << int(m[3])
                    for m in map(_DEFINE_RE.match, f) if m}
    except OSError as e:
        sys.exit(f"mknor: {e}")


def read_names(defines: dict, prefix: str) -> dict:
    """value -> name, for the defines that start with `prefix`. The name is
    the rest of the define in lower case with dashes: PLATFORM_HAPS_BOOT is
    haps-boot."""
    return {value: name[len(prefix):].lower().replace("_", "-")
            for name, value in defines.items() if name.startswith(prefix)}
