"""Decides whether an abidiff report (run with --leaf-changes-only --no-added-syms) holds only
changes that keep games built against the older release working. Used by the `abi` job in
.github/workflows/ci.yml when abidiff reports any change.

Compatible, besides what abidiff already leaves out (new functions, new enum values): fields added
after the old end of the input structs that carry struct_size, which the SDK reads only as far as
the game's struct_size reaches. Anything else, or anything this script doesn't recognize, is not.

Usage: python3 abi-check.py <abidiff report>; exit status 0 when every change is compatible.
"""

import re
import sys

GROWABLE_STRUCTS = {"rca_config", "rca_session_options", "rca_transport"}

SUMMARY = re.compile(r"^Removed/Changed/Added (functions|variables) summary: (\d+) Removed, (\d+) Changed")
TYPE_BLOCK = re.compile(r"^'(\w+) (\w+) at [^']*' changed:$")
SIZE_GREW = re.compile(r"^  type size changed from (\d+) to (\d+) \(in bits\)$")
INSERTIONS = re.compile(r"^  \d+ data member insertions?:$")
INSERTED_MEMBER = re.compile(r"^    '.*', at offset (\d+) \(in bits\)")


def incompatible_changes(report):
    problems = []
    block = None  # [kind, name, old size in bits or None, problems so far]
    blocks = []
    for line in report.splitlines():
        summary = SUMMARY.match(line)
        if summary:
            kind, removed, changed = summary.group(1), int(summary.group(2)), int(summary.group(3))
            if removed or changed:
                problems.append(f"{removed} {kind} removed, {changed} changed")
            continue
        start = TYPE_BLOCK.match(line)
        if start:
            block = [start.group(1), start.group(2), None, []]
            blocks.append(block)
            continue
        if block is None or not line.strip():
            continue  # The report's header lines, and blank lines between blocks.
        grew = SIZE_GREW.match(line)
        if grew:
            block[2] = int(grew.group(1))
            continue
        if INSERTIONS.match(line):
            continue
        inserted = INSERTED_MEMBER.match(line)
        if inserted and block[2] is not None and int(inserted.group(1)) >= block[2]:
            continue
        block[3].append(line.strip())

    for kind, name, old_size, unexpected in blocks:
        if kind != "struct" or name not in GROWABLE_STRUCTS:
            problems.append(f"{kind} {name} changed (only fields added at the end of "
                            f"{', '.join(sorted(GROWABLE_STRUCTS))} are compatible)")
        elif old_size is None or unexpected:
            detail = "; ".join(unexpected) or "its size didn't grow"
            problems.append(f"struct {name} changed other than by fields added at its end: {detail}")
    if not blocks and not problems:
        problems.append("abidiff reported a change this script doesn't recognize")
    return problems


def main():
    with open(sys.argv[1], encoding="utf-8") as report:
        problems = incompatible_changes(report.read())
    for problem in problems:
        print(f"Incompatible: {problem}")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
