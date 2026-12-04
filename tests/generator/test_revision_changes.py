"""A revision's changes are listed as bullets after a one-sentence summary.

D34, SB-1.9 (RTM Doc_02), decided 2026-11-28 so the major points are read first: an entry of
spec/ife_header.json's `revisions` may carry `changes`, a list of non-empty strings in the order a
reader should meet them. The document's Revision History renders the summary, then each change as
a bullet under it, and the release notes tools/release_guard.py writes render the same list, so
the changelog and the document cannot disagree. `validate()` refuses a `changes` that is not a list
of non-empty strings.

Amended 2026-12-02 (R-10.20, RTM Doc_02), so a reader knows where to look: each change is an object,
its `text` and the `sections` it modifies, the anchors of the specification's sections. The
document renders the sections after the bullet, `[Title, Title]`, as cross-references; the release
notes print their titles. `validate()` refuses a change that names no section, and, given the
narrative, one naming a section the narrative does not anchor.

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
_CHANGES = [
    {"text": "The first change.", "sections": ["ife-tile-table"]},
    {"text": "The second change, packed as major << 8 | minor.", "sections": ["ife-cipher", "ife-file-summary"]},
]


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

    narrative = (_REPO_ROOT / "spec" / "ife_spec.adoc").read_text(encoding="utf-8")
    problems, _ = validate(fields, constants, header, narrative)
    if problems:
        failures.append(f"a list of changes was refused: {problems}")
    history = emit_revision_history(header, "0" * 64).splitlines()
    bullets = {
        "The first change.": "* The first change. [xref:ife-tile-table[xrefstyle=basic]]",
        "The second change, packed as major << 8 | minor.":
            "* The second change, packed as major << 8 | minor. "
            "[xref:ife-cipher[xrefstyle=basic], xref:ife-file-summary[xrefstyle=basic]]",
    }
    for text, bullet in bullets.items():
        if bullet not in history:
            failures.append(f"the document's history does not list {text!r} with its sections: {history}")
    first = next((i for i, line in enumerate(history) if line.startswith("* The first change.")), -1)
    if first < history.index("A one-sentence summary."):
        failures.append("a change comes before the summary in the document's history")
    release = notes(header, narrative).splitlines()
    for line in ("- The first change. [Tile Table]",
                 "- The second change, packed as major << 8 | minor. [Codec Cipher, File Summary]"):
        if line not in release:
            failures.append(f"the release notes do not list {line!r}: {release}")

    for wrong in ("one string", ["", "a change"], [3], ["a bare sentence"],
                  [{"text": "No sections.", "sections": []}], [{"text": "", "sections": ["ife-cipher"]}]):
        bad = copy.deepcopy(header)
        next(r for r in bad["revisions"] if r["version"] == current)["changes"] = wrong
        problems, _ = validate(fields, constants, bad)
        if not any("change" in p for p in problems):
            failures.append(f"changes = {wrong!r} was accepted")

    # A section the narrative does not anchor is refused, naming it.
    bad = copy.deepcopy(header)
    next(r for r in bad["revisions"] if r["version"] == current)["changes"] = [
        {"text": "A change.", "sections": ["ife-no-such-section"]}]
    problems, _ = validate(fields, constants, bad, narrative)
    if not any("ife-no-such-section" in p for p in problems):
        failures.append(f"a change naming an unanchored section was accepted: {problems}")

    for failure in failures:
        print(failure, file=sys.stderr)
    if not failures:
        print("revision changes: listed as bullets in the document and the release notes; malformed lists refused")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
