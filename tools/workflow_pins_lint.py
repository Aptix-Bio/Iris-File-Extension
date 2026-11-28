#!/usr/bin/env python3
"""Fail when a workflow could run moved code or hand a step more access than it uses.

CI-4.3 (RTM Pipeline_04). Three rules:
- every `uses:` of a remote action names a 40-hex commit with its version in a comment, since a
  tag can be moved to other code after a run passes;
- every workflow starts from `permissions: {}`, so a job holds only what it is granted itself;
- every `actions/checkout` sets `persist-credentials: false`, so no later step finds the token
  in the checkout's git configuration.

Lines are read as text, so no YAML parser is needed; tools/workflow_text.py lists the files and
prints the report, as it does for tools/runner_labels_lint.py.

Usage: tools/workflow_pins_lint.py [--quiet] [workflow ...]   (non-zero exit on any finding)
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

from workflow_text import display_name, report, workflow_files

USES = re.compile(r"^(\s*)(?:-\s+)?uses:\s*([^\s#]+)\s*(#.*)?$")
PINNED = re.compile(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_./-]+@[0-9a-f]{40}$")
VERSION_COMMENT = re.compile(r"^#\s*v?\d+(?:\.\d+)*\S*\s*$")


def _ends_step(line: str, keys: int) -> bool:
    """Whether `line` lies past a step whose keys are indented by `keys`: it is less indented,
    as the next `- ` item is."""
    if not line.strip():
        return False
    depth = len(line) - len(line.lstrip())
    return depth < keys


def _step_body(following: list[str], keys: int) -> list[str]:
    """The lines of `following` that belong to the step whose keys are indented by `keys`."""
    end = next((at for at, line in enumerate(following) if _ends_step(line, keys)), len(following))
    return [line.strip() for line in following[:end]]


def findings(workflow: Path) -> list[str]:
    lines = workflow.read_text().splitlines()
    name = display_name(workflow)
    out = []
    if "permissions: {}" not in (line.rstrip() for line in lines):
        out.append(f"{name}: no workflow-level `permissions: {{}}`")
    for number, line in enumerate(lines, start=1):
        match = USES.match(line)
        if not match:
            continue
        indent, target, comment = match.group(1), match.group(2), match.group(3)
        where = f"{name}:{number}"
        if target.startswith("./") or target.startswith("docker://"):
            continue
        if not PINNED.match(target):
            out.append(f"{where}: '{target}' is not pinned by a 40-hex commit")
        elif not comment or not VERSION_COMMENT.match(comment):
            out.append(f"{where}: '{target}' has no version comment (# vX.Y.Z)")
        if target.startswith("actions/checkout@"):
            # The step's keys share one indent, two past its `- `.
            keys = len(indent) + (2 if line.lstrip().startswith("-") else 0)
            if "persist-credentials: false" not in _step_body(lines[number:], keys):
                out.append(f"{where}: actions/checkout without `persist-credentials: false`")
    return out


def main(argv: list[str]) -> int:
    named = [a for a in argv if not a.startswith("--")]
    return report(workflow_files(named), findings, "workflow pin", "every action pinned by commit, "
                  "every workflow from `permissions: {}`, every checkout without credentials",
                  "--quiet" in argv)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
