import json
from pathlib import Path
import sys

import pytest

import avis_world  # noqa: F401  (holds native libraries to one thread before numpy loads, 04b §10)

TOOL_ROOT = Path(__file__).resolve().parents[1]
REPOSITORY_ROOT = TOOL_ROOT.parents[1]
GOLDEN_VECTORS_PATH = REPOSITORY_ROOT / "tests" / "data" / "geo" / "golden_vectors.json"

# The scripts aren't part of the package; the tests import them directly.
sys.path.insert(0, str(TOOL_ROOT / "scripts"))


@pytest.fixture(scope="session")
def golden_vectors() -> dict:
    with open(GOLDEN_VECTORS_PATH, encoding="utf-8") as file:
        return json.load(file)
