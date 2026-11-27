"""Avis world builder: converts canonical recordings into world asset packs (04b)."""

__version__ = "0.1.0"

from avis_world.parallel import fix_native_threads

fix_native_threads()  # before numpy loads OpenBLAS: one native thread per process (04b §10)
