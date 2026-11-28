"""A revision's changes are listed as bullets after a one-sentence summary.

D34, SB-1.9 (RTM Doc_02), decided 2026-11-28 so the major points are read first: an entry of
spec/ife_header.json's `revisions` may carry `changes`, a list of non-empty strings in the order a
reader should meet them. The document's Revision History renders the summary, then each change as
a bullet under it, and the release notes tools/release_guard.py writes render the same list, so
the changelog and the document cannot disagree. `validate()` refuses a `changes` that is not a list
of non-empty strings.

Stdlib-only, like test_deprecated.py: a plain script that exits non-zero on failure.
"""

from __future__ import annotations

import copy
import json
import sys
from pathlib import Path
from typing import Any

_REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(_REPO_ROOT))
sys.path.insert(0, str(_REPO_ROOT / "tools"))

from generator.emit.docs import emit_revision_history  # noqa: E402
from generator.validate import validate  # noqa: E402
from release_guard import notes  # noqa: E402

# The second carries a `|`, which a list prints as it is.
_CHANGES = ["The first change.", "The second change, packed as major << 8 | minor."]


def _load(name: str) -> dict[str, Any]:
    with open(_REPO_ROOT / "spec" / name, encoding="utf-8") as handle:
        loaded: dict[str, Any] = json.load(handle)
    return loaded


def main() -> int:
    failures: list[str] = []
    fields, constants = _load("ife_fields.json"), _load("ife_constants.json")
    header = copy.deepcopy(_load("ife_header.json"))
    current = f"{header['version']['major']}.{header['version']['minor']}"
    entry = next(r for r in header["revisions"] if r["version"] == current)
    entry["summary"] = "A one-sentence summary."
    entry["changes"] = list(_CHANGES)

    problems, _ = validate(fields, constants, header)
    if problems:
        failures.append(f"a list of changes was refused: {problems}")
    history = emit_revision_history(header, "0" * 64).splitlines()
    for change in _CHANGES:
        if f"* {change}" not in history:
            failures.append(f"the document's history does not list {change!r} as a bullet")
    if history.index("* " + _CHANGES[0]) < history.index("A one-sentence summary."):
        failures.append("a change comes before the summary in the document's history")
    release = notes(header).splitlines()
    for change in _CHANGES:
        if f"- {change}" not in release:
            failures.append(f"the release notes do not list {change!r} as a bullet")

    for wrong in ("one string", ["", "a change"], [3]):
        bad = copy.deepcopy(header)
        next(r for r in bad["revisions"] if r["version"] == current)["changes"] = wrong
        problems, _ = validate(fields, constants, bad)
        if not any("changes" in p for p in problems):
            failures.append(f"changes = {wrong!r} was accepted")

    for failure in failures:
        print(failure, file=sys.stderr)
    if not failures:
        print("revision changes: listed as bullets in the document and the release notes; malformed lists refused")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
