"""The specification carries no development history (D38, RTM Doc_03).

Its narrative, its JSON prose and its revision history state what a revision requires; a
decision's date, a change between drafts or an open question is development, kept in
development/ARCHITECTURE.md and the plans. A date appears in the specification only as a
revision's ratification date. `validate()` refuses a date anywhere else in the text a reader
of the specification sees: a revision's summary or changes, a description, a deprecation
reason or a conformance requirement in the JSON, and a line of the narrative. AsciiDoc
comments are not rendered, so a date there is the author's business.

Stdlib-only, like test_revision_changes.py: a plain script that exits non-zero on failure.
"""

from __future__ import annotations

import copy
import json
import sys
from pathlib import Path
from typing import Any

_REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(_REPO_ROOT))

from generator.validate import validate  # noqa: E402

_DATED = "a rule (decided 2026-11-25)"


def _load(name: str) -> dict[str, Any]:
    with open(_REPO_ROOT / "spec" / name, encoding="utf-8") as handle:
        loaded: dict[str, Any] = json.load(handle)
    return loaded


def _refuses(problems: list[str], where: str) -> bool:
    return any("carries a date" in p and where in p for p in problems)


def main() -> int:
    failures: list[str] = []
    fields, constants, header = _load("ife_fields.json"), _load("ife_constants.json"), _load("ife_header.json")
    narrative = (_REPO_ROOT / "spec" / "ife_spec.adoc").read_text(encoding="utf-8")
    current = f"{header['version']['major']}.{header['version']['minor']}"

    # The control: the specification as it stands carries no date but its ratifications.
    problems, _ = validate(fields, constants, header, narrative)
    if problems:
        failures.append(f"the specification as it stands was refused: {problems}")

    dated = copy.deepcopy(header)
    entry = next(r for r in dated["revisions"] if r["version"] == current)
    entry["changes"][0]["text"] = _DATED
    problems, _ = validate(fields, constants, dated, narrative)
    if not _refuses(problems, f"revision {current!r} change 1"):
        failures.append(f"a dated change was not refused: {problems}")

    dated = copy.deepcopy(header)
    next(r for r in dated["revisions"] if r["version"] == current)["summary"] = _DATED
    problems, _ = validate(fields, constants, dated, narrative)
    if not _refuses(problems, f"revision {current!r} summary"):
        failures.append(f"a dated summary was not refused: {problems}")

    dated_fields = copy.deepcopy(fields)
    dated_fields["blocks"]["TILE_TABLE"]["fields"]["ife_version"]["1.0"][0]["description"] = _DATED
    problems, _ = validate(dated_fields, constants, header, narrative)
    if not _refuses(problems, "ife_fields.json"):
        failures.append(f"a dated field description was not refused: {problems}")

    dated_constants = copy.deepcopy(constants)
    members = dated_constants["annotation_types"]["ife_version"]
    png = next(m for group in members.values() for name, m in group.items() if name == "ANNOTATION_PNG")
    png["deprecated"]["reason"] = _DATED
    problems, _ = validate(fields, dated_constants, header, narrative)
    if not _refuses(problems, "ife_constants.json"):
        failures.append(f"a dated deprecation reason was not refused: {problems}")

    problems, _ = validate(fields, constants, header, narrative + "\nThis was settled on 2026-11-25.\n")
    if not _refuses(problems, "ife_spec.adoc line"):
        failures.append(f"a dated narrative line was not refused: {problems}")

    # What stays: a revision's ratification date, and a date in an AsciiDoc comment.
    commented = narrative + "\n// TODO(draft): revisit after 2026-11-25.\n"
    problems, _ = validate(fields, constants, header, commented)
    if problems:
        failures.append(f"a date in an AsciiDoc comment was refused: {problems}")
    if not any(r.get("date") for r in header["revisions"]):
        failures.append("no revision carries a ratification date, so the exemption is untested")

    for failure in failures:
        print(f"FAIL: {failure}")
    if not failures:
        print("test_spec_dates: all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
