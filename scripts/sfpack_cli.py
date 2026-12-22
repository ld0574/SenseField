#!/usr/bin/env python3
"""Wrapper script for the SenseField .sfpack v1 CLI."""

from __future__ import annotations

import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
if str(REPO_ROOT / "python") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "python"))

from mapassist.sfpack.cli import main  # noqa: E402

if __name__ == "__main__":
    raise SystemExit(main())
