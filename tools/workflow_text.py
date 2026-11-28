"""The workflow files and the report the workflow lints share.

tools/runner_labels_lint.py and tools/workflow_pins_lint.py each read .github/workflows/ as text,
one rule set apiece; this module lists the files and prints the report, so the two lints differ
only in their rules (CI-4.3).
"""
from __future__ import annotations

import sys
from collections.abc import Callable, Sequence
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WORKFLOWS = ROOT / ".github" / "workflows"


def workflow_files(named: Sequence[str]) -> list[Path]:
    """The workflows named on the command line, or every one under .github/workflows/."""
    if named:
        return [Path(name) for name in named]
    return sorted(WORKFLOWS.glob("*.yml")) + sorted(WORKFLOWS.glob("*.yaml"))


def display_name(workflow: Path) -> str:
    """The path a finding names: repository-relative where the file is in the repository."""
    return str(workflow.relative_to(ROOT)) if workflow.is_relative_to(ROOT) else str(workflow)


def report(workflows: list[Path], findings: Callable[[Path], list[str]], kind: str, clean: str,
           quiet: bool) -> int:
    """Run `findings` over `workflows`, print each finding to stderr, and return the exit code."""
    if not workflows:
        print(f"no workflow files under {WORKFLOWS}", file=sys.stderr)
        return 1
    problems = [finding for workflow in workflows for finding in findings(workflow)]
    for problem in problems:
        print(problem, file=sys.stderr)
    if problems:
        print(f"{len(problems)} {kind} problem(s)", file=sys.stderr)
        return 1
    if not quiet:
        print(f"{kind}s: {len(workflows)} workflow(s), {clean}")
    return 0
