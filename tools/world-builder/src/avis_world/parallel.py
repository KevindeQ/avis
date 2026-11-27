"""Parallelism across tiles only (04b §10, D-256).

A build is deterministic regardless of its worker count: work is split only into independent per-tile
jobs (one tile, or one LOD cell), each job runs on one thread in a fixed order, and the results come back
in the order the jobs were given. The jobs are pure functions of their arguments, so running them in
this process (one worker) or in others (several) gives the same results bit for bit.

Workers are processes, not threads: the per-tile work is largely Python (the LODs' collapse checks), which
threads under the GIL wouldn't speed up. Native libraries that thread on their own (OpenBLAS, OpenMP) are
held to one thread in every process, so a reduction's order never depends on the machine
(``fix_native_threads``, applied when the package is imported).
"""

from __future__ import annotations

from collections.abc import Callable, Iterable
from concurrent.futures import ProcessPoolExecutor
import multiprocessing
import os

NATIVE_THREAD_VARIABLES = ("OPENBLAS_NUM_THREADS", "OMP_NUM_THREADS", "MKL_NUM_THREADS")


def fix_native_threads() -> None:
    """One thread for the native libraries of this process and of the workers it starts (they inherit it)."""
    for name in NATIVE_THREAD_VARIABLES:
        os.environ[name] = "1"


class TilePool:
    """Runs per-tile jobs on ``workers`` processes (one: in this process), results in the jobs' order."""

    def __init__(self, workers: int = 1):
        if workers < 1:
            raise ValueError(f"the worker count must be at least 1, not {workers}")
        self.workers = int(workers)
        self._executor: ProcessPoolExecutor | None = None

    def map(self, function: Callable, jobs: Iterable[tuple]) -> list:
        """``function(*job)`` for every job; ``function`` must be a module-level function (it's pickled)."""
        jobs = list(jobs)
        if self.workers == 1 or len(jobs) < 2:
            return [function(*job) for job in jobs]
        if self._executor is None:
            fix_native_threads()
            self._executor = ProcessPoolExecutor(self.workers, mp_context=multiprocessing.get_context("spawn"))
        chunk = max(1, len(jobs) // (4 * self.workers))
        return list(self._executor.map(function, *zip(*jobs), chunksize=chunk))

    def close(self) -> None:
        if self._executor is not None:
            self._executor.shutdown()
            self._executor = None

    def __enter__(self) -> TilePool:
        return self

    def __exit__(self, *_) -> None:
        self.close()


SERIAL = TilePool(1)
