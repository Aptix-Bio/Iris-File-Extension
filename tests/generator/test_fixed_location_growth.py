"""A block at a fixed location may grow by an appended field; a smaller one is refused.

SB-1.7 (RTM Wire_15). FILE_HEADER is the one block at a fixed location, and the witness records
the bytes it occupies from the start of file. A field appended in a new version group raises that
size and moves no shipped field, so a reader of an earlier version reads the fields it knows and a
later reader gates the new one on the file's version; `check_permanence` allows it, as it allows
an array entry to grow. A smaller size means a shipped field was removed or narrowed, and a block
that stops or starts being at a fixed location moves real bytes; both are refused.

Stdlib-only, like test_deprecated.py: a plain script that exits non-zero on failure.
"""

from __future__ import annotations

import sys
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(_REPO_ROOT))

from generator.validate import check_permanence  # noqa: E402

_SHIPPED = 38
# (the size the spec derives now, the size the witness recorded, whether the gate refuses it)
_CASES: tuple[tuple[int | None, int | None, bool], ...] = (
    (_SHIPPED, _SHIPPED, False),
    (_SHIPPED + 8, _SHIPPED, False),
    (_SHIPPED - 8, _SHIPPED, True),
    (None, _SHIPPED, True),
    (_SHIPPED, None, True),
    (None, None, False),
)


def main() -> int:
    failures: list[str] = []
    for current, recorded, refused in _CASES:
        errors = check_permanence(
            {"FILE_HEADER": {"from_sof": current}}, {"FILE_HEADER": {"from_sof": recorded}}, "blocks"
        )
        if bool(errors) != refused:
            expected = "refused" if refused else "allowed"
            failures.append(f"from_sof {recorded} -> {current}: expected {expected}, got {errors}")
    for failure in failures:
        print(failure, file=sys.stderr)
    if not failures:
        print(f"fixed-location growth: {len(_CASES)} cases as expected")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
