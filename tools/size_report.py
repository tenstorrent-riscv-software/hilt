#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.

"""Collect and compare the sizes of the HILT images.

collect: read the section and symbol sizes of each image with binutils, and
         the memory regions from its linker map, and write them to one JSON
         file.

compare: render a markdown report from two of those files.

The compare step is run by CI on files produced by pull request builds, so
it treats every string in them as untrusted.
"""

import argparse
import html
import itertools
import json
import os
import re
import subprocess
import sys

MARKER = "<!-- hilt-size-report -->"

# The heap is whatever the image leaves free in its data region, so its size
# says nothing that the other sections do not.
SKIP_SECTIONS = {".heap"}

# The row for the raw binary, which is what gets loaded or put in the ROM.
BINARY = "binary"

BAR_WIDTH = 30
# A square for each section in the bar of what an image is made of. There
# are only eight coloured squares, so the last one is shared.
SQUARES = "🟦🟪🟧🟩🟨🟥🟫⬛"

TOP_SYMBOLS = 10
MAX_IMAGES = 8
MAX_SECTIONS = 32
MAX_REGIONS = 16
MAX_REPORT = 60000


def run(*cmd):
    return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout


SECTION = re.compile(r"^\s*\d+\s+(\S+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s")


def read_sections(objdump, elf):
    """Return (name, size, address, load address or None) for each section
    that takes up memory."""
    sections = []
    lines = run(objdump, "-h", elf).splitlines()
    # Each section is a line of numbers and then a line of flags.
    for line, flags in itertools.pairwise(lines):
        m = SECTION.match(line)
        if not m:
            continue
        flags = flags.replace(",", " ").split()
        # Debug info and the like is not loaded.
        if "ALLOC" not in flags or m.group(1) in SKIP_SECTIONS:
            continue
        size, vma, lma = (int(n, 16) for n in m.groups()[1:])
        sections.append((m.group(1), size, vma, lma if "LOAD" in flags else None))
    return sections


def read_regions(path):
    """Return (name, origin, length) for the memory regions in a linker map."""
    regions = []
    found = False
    with open(path, errors="replace") as f:
        for line in f:
            fields = line.split()
            if not found:
                found = fields[:2] == ["Name", "Origin"]
            elif len(fields) < 3:
                break
            elif fields[0] != "*default*":
                regions.append((fields[0], int(fields[1], 16), int(fields[2], 16)))
    return regions


def region_use(regions, sections):
    """Return {region: {used, size}} for the regions an image uses.

    The heap and the stack are not counted, so this is what the image needs
    rather than what it reserves.
    """
    use = {}
    for name, size, vma, lma in sections:
        # Initialised data that is copied takes up space in two places.
        for addr in {vma, vma if lma is None else lma}:
            for region, origin, length in regions:
                if origin <= addr < origin + length:
                    entry = use.setdefault(region, {"used": 0, "size": length})
                    entry["used"] += size
                    break
    return use


def read_symbols(nm, elf):
    """Return {symbol: size} for the symbols that have a size."""
    symbols = {}
    for line in run(nm, "-S", "--size-sort", elf).splitlines():
        fields = line.split(maxsplit=3)
        if len(fields) != 4:
            continue
        # Static symbols can share a name, so add them up.
        symbols[fields[3]] = symbols.get(fields[3], 0) + int(fields[1], 16)
    return symbols


def collect(args):
    result = {"images": {}}
    for spec in args.image:
        name, _, elf = spec.partition("=")
        if not elf:
            sys.exit(f"--image wants NAME=ELF, got {spec!r}")
        stem = os.path.splitext(elf)[0]
        sections = read_sections(args.cross_prefix + "objdump", elf)
        if not sections:
            sys.exit(f"no sections found in {elf}")
        result["images"][name] = {
            "regions": region_use(read_regions(stem + ".map"), sections),
            "sections": {s[0]: s[1] for s in sections},
            "binary": os.path.getsize(stem + ".bin"),
            "symbols": read_symbols(args.cross_prefix + "nm", elf),
        }

    with open(args.output, "w") as f:
        json.dump(result, f)

    # Draw it as well. There is no baseline here, so no changes are shown.
    images = load(args.output)
    print(*bars(images, {}), "", sep="\n")
    for names, bar, legend in makeup(images):
        print(", ".join(names) + " by section:", bar, legend, "", sep="\n")
    for name, image in result["images"].items():
        for section, nbytes in image["sections"].items():
            print(f"{name} {section}: {nbytes}")
        print(f"{name} {BINARY}: {image['binary']}")


def clean(text, limit=160):
    """Make an untrusted string safe to put in a markdown code span."""
    text = re.sub(r"[^A-Za-z0-9_./:()<>+,*&~ \"'=@%#\[\]{}$-]", "?", str(text))
    return text[:limit]


def as_int(value):
    return value if isinstance(value, int) and not isinstance(value, bool) else 0


def as_dict(value):
    return value if isinstance(value, dict) else {}


def load(path):
    """Return {image: {regions, sections, binary, symbols}}, or {} if the
    file is not there."""
    if not path or not os.path.exists(path):
        return {}
    try:
        with open(path) as f:
            images = as_dict(as_dict(json.load(f)).get("images"))
    except (OSError, ValueError) as e:
        print(f"skipping {path}: {e}", file=sys.stderr)
        return {}
    out = {}
    for name in list(images)[:MAX_IMAGES]:
        image = as_dict(images[name])
        sections = as_dict(image.get("sections"))
        regions = as_dict(image.get("regions"))
        out[clean(name, 32)] = {
            "regions": {
                clean(k, 32): {
                    "used": as_int(as_dict(regions[k]).get("used")),
                    "size": as_int(as_dict(regions[k]).get("size")),
                }
                for k in list(regions)[:MAX_REGIONS]
            },
            "sections": {k: sections[k] for k in list(sections)[:MAX_SECTIONS]},
            "binary": image.get("binary"),
            "symbols": as_dict(image.get("symbols")),
        }
    return out


def delta(base, head):
    """Format a change, or an empty cell when there is no baseline."""
    if base is None:
        return ""
    d = head - base
    if d == 0:
        return "0"
    pct = f" ({d / base:+.2%})" if base else ""
    return f"**{d:+,}**{pct}"


def bars(head, base):
    """A bar for each memory region of each image, as lines of text."""
    rows = []
    for image in head:
        base_regions = base[image]["regions"] if image in base else {}
        for region, v in head[image]["regions"].items():
            if v["size"] <= 0:
                continue
            d = v["used"] - base_regions[region]["used"] if region in base_regions else 0
            rows.append((f"{image} {region}", v["used"], v["size"], d))
    width = max((len(r[0]) for r in rows), default=0)
    out = []
    for label, used, size, d in rows:
        share = min(max(used / size, 0), 1)
        full = round(share * BAR_WIDTH)
        # Show that something is there, however little.
        full = max(full, 1) if used > 0 else 0
        line = (
            f"{label:<{width}}  "
            + "\u2588" * full
            + "\u2591" * (BAR_WIDTH - full)
            + f"  {share:>5.1%} of {size:,}"
        )
        out.append(line + (f" ({d:+,})" if d else ""))
    return out


def makeup(head):
    """What the images are made of: (images, bar, legend) for each group of
    images that have the same sections."""
    groups = {}
    for image in head:
        sizes = [(clean(k, 32), as_int(v)) for k, v in head[image]["sections"].items()]
        sizes = tuple((k, v) for k, v in sizes if v > 0)
        if sizes:
            groups.setdefault(sizes, []).append(image)

    out = []
    for sizes, images in groups.items():
        # Sections past the last square share it.
        last = len(SQUARES) - 1
        parts = list(sizes[:last])
        if len(sizes) > last:
            parts.append(("other", sum(v for _, v in sizes[last:])))
        total = sum(v for _, v in parts)

        # At least one cell each, then the largest remainders get the rest.
        exact = [v / total * BAR_WIDTH for _, v in parts]
        cells = [max(int(e), 1) for e in exact]
        while sum(cells) < BAR_WIDTH:
            i = max(range(len(cells)), key=lambda i: exact[i] - cells[i])
            cells[i] += 1
        while sum(cells) > BAR_WIDTH:
            i = min(
                (i for i in range(len(cells)) if cells[i] > 1),
                key=lambda i: exact[i] - cells[i],
            )
            cells[i] -= 1

        bar = "".join(sq * n for sq, n in zip(SQUARES, cells))
        legend = " · ".join(
            f"{sq} {name} {v / total:.1%}" for sq, (name, v) in zip(SQUARES, parts)
        )
        out.append((images, bar, legend))
    return out


def rows_for(head, base):
    """Rows of (item, size, baseline size or None) for one image."""
    sections = head["sections"]
    base_sections = base["sections"] if base else {}
    rows = []
    # Sections of this build, then any that only the baseline has.
    for name in [*sections, *(s for s in base_sections if s not in sections)]:
        b = as_int(base_sections.get(name)) if base else None
        rows.append((clean(name, 32), as_int(sections.get(name)), b))
    b = as_int(base["binary"]) if base else None
    rows.append((BINARY, as_int(head["binary"]), b))
    return rows


def symbol_changes(head, base):
    """The largest symbol changes of one image, as lines of text."""
    h, b = head["symbols"], base["symbols"]
    changes = []
    for name in set(h) | set(b):
        d = as_int(h.get(name)) - as_int(b.get(name))
        if d:
            changes.append((d, str(name)))
    if not changes:
        return []
    changes.sort(key=lambda c: (-abs(c[0]), c[1]))
    plural = "s" * (len(changes) != 1)
    lines = [f"{len(changes)} symbol{plural} changed:"]
    lines += [f"{d:+8,}  {clean(name)}" for d, name in changes[:TOP_SYMBOLS]]
    return lines


def compare(args):
    head = load(args.head)
    base = load(args.base)

    out = [MARKER, "### Size report", ""]

    if not head:
        out.append("No size data was produced by this build.")
    elif not base:
        out.append("No baseline from main was found, so only absolute sizes are shown.")
    else:
        sha = re.sub(r"[^0-9a-f]", "", args.base_sha or "")
        wanted = re.sub(r"[^0-9a-f]", "", args.wanted_base_sha or "")
        where = f" at `{sha[:12]}`" if sha else ""
        out.append(f"Change against main{where}. Sizes are in bytes.")
        if wanted and wanted != sha:
            note = (
                f"Note: there was no finished build of `{wanted[:12]}`, which is"
                " what this should be compared with, so the changes shown may"
                " include other commits."
            )
            out += ["", note]

    chart = bars(head, base)
    if chart:
        note = "Memory use, without the heap and the stack:"
        out += ["", note, "", "```", *chart, "```"]
    for images, bar, legend in makeup(head):
        names = ", ".join(f"`{n}`" for n in images)
        out += ["", f"{names} by section:", "", bar, "", legend]

    table = []
    changed = False
    symbols = {}  # rendered changes -> images that have exactly those
    for image in head:
        image_base = base.get(image)
        new = bool(base) and image_base is None
        rows = rows_for(head[image], image_base)
        total = sum(size for item, size, _ in rows if item != BINARY)
        for i, (item, size, b) in enumerate(rows):
            name = f"`{image}`" + " (new)" * new if i == 0 else ""
            share = f"{size / total:.1%}" if total and item != BINARY else ""
            table.append(
                f"| {name} | `{item}` | {size:,} | {share} | {delta(b, size)} |"
            )
            changed = changed or new or (b is not None and b != size)
        if image_base:
            lines = symbol_changes(head[image], image_base)
            if lines:
                symbols.setdefault(tuple(lines), []).append(image)

    if base and not changed:
        out += ["", "No size change."]
    if table:
        out += ["", "| Image | Item | Size | Share | Change |", "|---|---|--:|--:|--:|", *table]

    # The images are the same code linked at different addresses, so they
    # mostly change in the same way.
    for lines, images in symbols.items():
        names = ", ".join(f"<code>{html.escape(n)}</code>" for n in images)
        out += [
            "",
            f"<details><summary>Largest symbol changes: {names}</summary>",
            "",
            "```",
            *lines,
            "```",
            "",
            "</details>",
        ]

    text = "\n".join(out).rstrip() + "\n"
    if len(text) > MAX_REPORT:
        text = text[:MAX_REPORT] + "\n\n(truncated)\n"

    if args.output == "-":
        sys.stdout.write(text)
    else:
        with open(args.output, "w") as f:
            f.write(text)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("collect", help="gather numbers from a build")
    p.add_argument(
        "--image",
        action="append",
        required=True,
        metavar="NAME=ELF",
        help="image name and its ELF, with the .bin next to it; can be repeated",
    )
    p.add_argument(
        "--cross-prefix",
        default="riscv64-unknown-elf-",
        help="prefix of the binutils to use (default: %(default)s)",
    )
    p.add_argument("-o", "--output", required=True)
    p.set_defaults(func=collect)

    p = sub.add_parser("compare", help="render a markdown report")
    p.add_argument("--head", required=True, help="file written by collect")
    p.add_argument("--base", help="the same from the baseline build, if any")
    p.add_argument("--base-sha", help="commit the baseline was built from")
    p.add_argument(
        "--wanted-base-sha",
        help="commit the baseline should have been built from, if known",
    )
    p.add_argument("-o", "--output", default="-")
    p.set_defaults(func=compare)

    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
