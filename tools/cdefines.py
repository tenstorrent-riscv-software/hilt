# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
#
# Read the #defines of a C header for python scripts to understand

import os
import re
import sys

_DEFINE_RE = re.compile(
    r"^\s*#\s*define\s+(\w+)\s+(0[xX][0-9a-fA-F]+|\d+)[uUlL]*\s*(?:/\*.*|//.*)?$")


def read_defines(path: str) -> dict:
    """name -> value for every '#define NAME <integer literal>' in a C header."""
    try:
        with open(path) as f:
            return {m[1]: int(m[2], 0)
                    for m in map(_DEFINE_RE.match, f) if m}
    except OSError as e:
        sys.exit(f"mknor: {e}")
