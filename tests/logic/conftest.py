# SPDX-License-Identifier: GPL-2.0-only
"""The device trees of the logic tier: boards from emu68-common, and those in tests/trees/."""
from __future__ import annotations

from pathlib import Path

import pytest

OWN = Path(__file__).resolve().parents[1] / "trees"
BOARDS = ("cm4", "cm4-guest", "pi5", "pi5-v26", "pi5-guest")


@pytest.fixture(scope="session")
def blobs(tree_blobs) -> Path:
    """The folder with every tree compiled."""
    return tree_blobs(*BOARDS, *(path.stem for path in sorted(OWN.glob("*.dts"))), own=OWN)
