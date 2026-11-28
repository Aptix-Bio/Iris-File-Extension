"""A block whose payload follows its header gains no header field after its first version.

SB-1.7 (RTM Wire_15). An array's entries, a byte array's bytes and an image block's label begin
where the header ends, and nothing on the wire records how long that header is: a reader of an
earlier version starts the payload where its own version's header ends. A header field appended
by a later version would therefore move every older reader's payload, so `validate()` refuses it.
A block at a fixed location, or one with nothing after its header, may grow (a fixed block's
size is checked by tests/generator/test_fixed_location_growth.py).

Which blocks have a payload is decided by the schema's structure and never by a field's name: an
array's or a byte array's COUNT comes from its primitive, and a plain BLOCK's payload from its
`payload` declaration. So IMAGE_BYTES with its size fields renamed is still refused, and a plain
block that gains a field merely named COUNT may still grow.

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

from generator.validate import validate  # noqa: E402

_NEW_GROUP = "200.0"
_REFUSED = ("IMAGES", "ICC_PROFILE", "IMAGE_BYTES", "CLINICAL_METADATA")
_ALLOWED = ("TILE_TABLE", "METADATA")
_PHRASE = "moves the payload"


def _load(name: str) -> dict[str, Any]:
    with open(_REPO_ROOT / "spec" / name, encoding="utf-8") as handle:
        loaded: dict[str, Any] = json.load(handle)
    return loaded


def _grown(fields: dict[str, Any], block: str) -> dict[str, Any]:
    out = copy.deepcopy(fields)
    spec = out["blocks"][block]
    spec.setdefault("fields", {"ife_version": {}})["ife_version"][_NEW_GROUP] = [
        {"name": "GROWN", "type": "u32", "description": "A field a later version appends."}
    ]
    return out


def _renamed_image_sizes(fields: dict[str, Any]) -> dict[str, Any]:
    """IMAGE_BYTES with its two size fields under other names, its payload declared by them."""
    out = copy.deepcopy(fields)
    spec = out["blocks"]["IMAGE_BYTES"]
    renames = {"TITLE_SIZE": "LABEL_LENGTH", "IMAGE_SIZE": "STREAM_LENGTH"}
    for field in spec["fields"]["ife_version"]["1.0"]:
        field["name"] = renames[field["name"]]
    spec["payload"] = list(renames.values())
    return out


def _grown_named(fields: dict[str, Any], block: str, name: str) -> dict[str, Any]:
    out = _grown(fields, block)
    out["blocks"][block]["fields"]["ife_version"][_NEW_GROUP][0]["name"] = name
    return out


def main() -> int:
    failures: list[str] = []
    constants = _load("ife_constants.json")
    header = copy.deepcopy(_load("ife_header.json"))
    header["version"] = {"major": 200, "minor": 0}
    header["revisions"].append({"version": _NEW_GROUP, "status": "draft", "authors": ["test"],
                                "summary": "A synthetic version."})
    fields = _load("ife_fields.json")
    for block in _REFUSED + _ALLOWED:
        problems, _ = validate(_grown(fields, block), constants, header)
        named = [p for p in problems if block in p and _PHRASE in p]
        if block in _REFUSED and not named:
            failures.append(f"{block}: a header field at {_NEW_GROUP} was not refused; problems: {problems}")
        if block in _ALLOWED and named:
            failures.append(f"{block}: a header field at {_NEW_GROUP} was refused: {named}")

    # The payload follows the structure: renamed size fields are still a payload, and a field
    # named COUNT on a block with nothing after its header is not.
    problems, _ = validate(_grown(_renamed_image_sizes(fields), "IMAGE_BYTES"), constants, header)
    if not [p for p in problems if "IMAGE_BYTES" in p and _PHRASE in p]:
        failures.append(f"IMAGE_BYTES with renamed size fields: growth was not refused; problems: {problems}")
    problems, _ = validate(_grown_named(fields, "METADATA", "COUNT"), constants, header)
    if [p for p in problems if "METADATA" in p and _PHRASE in p]:
        failures.append(f"METADATA gaining a field named COUNT was refused: {problems}")

    # A payload declaration names the block's own unsigned size fields.
    for sizes, phrase in ((["TITLE_SIZE", "NO_SUCH_FIELD"], "not one of its header fields"),):
        broken = copy.deepcopy(fields)
        broken["blocks"]["IMAGE_BYTES"]["payload"] = sizes
        problems, _ = validate(broken, constants, header)
        if not [p for p in problems if phrase in p]:
            failures.append(f"payload {sizes}: not refused with {phrase!r}; problems: {problems}")
    broken = copy.deepcopy(fields)
    broken["blocks"]["ICC_PROFILE"]["payload"] = ["COUNT"]
    problems, _ = validate(broken, constants, header)
    if not [p for p in problems if "already counts one" in p]:
        failures.append(f"a byte array declaring a payload was not refused; problems: {problems}")

    for failure in failures:
        print(failure, file=sys.stderr)
    if not failures:
        print(f"payload header growth: {len(_REFUSED)} refused, {len(_ALLOWED)} allowed, as expected")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
