#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
"""Print the version for the build banner.

This is `git describe --always --dirty`. A dirty tree is not described by any
commit, so " by <name>" is added to say whose tree it is: the git user.name of
the checkout, or the login name when that is not set.
"""
import getpass
import subprocess
import sys


def git(*args):
    r = subprocess.run(['git', *args], capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else ''


def main():
    tag = git('describe', '--always', '--dirty')
    if not tag:
        # Let meson's vcs_tag() use its fallback
        return 1

    if tag.endswith('-dirty'):
        try:
            author = git('config', 'user.name') or getpass.getuser()
        except (KeyError, OSError):
            author = ''
        # The name ends up inside a C string literal
        author = author.replace('"', '').replace('\\', '')
        if author:
            tag += f' by {author}'

    print(tag)
    return 0


if __name__ == '__main__':
    sys.exit(main())
