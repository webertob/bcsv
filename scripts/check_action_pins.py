#!/usr/bin/env python3
# Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
#
# This file is part of the BCSV library.
#
# Licensed under the MIT License. See LICENSE file in the project root
# for full license information.

"""Fail if any GitHub Actions `uses:` reference is not pinned to a full SHA.

Mutable tags can be retargeted by the action owner; release workflows here
handle signing/publishing credentials, so every action must be pinned to a
40-character commit SHA (with an optional version comment for humans).
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WORKFLOWS = ROOT / ".github" / "workflows"
USES_RE = re.compile(r"^\s*(?:-\s*)?uses:\s*([^\s#]+)")


def main() -> int:
    problems: list[str] = []
    checked = 0
    for path in sorted(WORKFLOWS.glob("*.yml")) + sorted(WORKFLOWS.glob("*.yaml")):
        for lineno, line in enumerate(path.read_text().splitlines(), 1):
            match = USES_RE.match(line)
            if not match:
                continue
            ref = match.group(1)
            if ref.startswith("./") or ref.startswith("docker://"):
                continue
            checked += 1
            if not re.search(r"@[0-9a-f]{40}$", ref):
                problems.append(f"{path.relative_to(ROOT)}:{lineno}: {ref} is not SHA-pinned")
    if problems:
        print("FAIL unpinned GitHub Actions:", file=sys.stderr)
        for problem in problems:
            print(f"  - {problem}", file=sys.stderr)
        return 1
    print(f"PASS all {checked} action references are pinned to full commit SHAs")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
