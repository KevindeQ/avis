"""Time synchronisation, calibration and deskew (04b §3) as far as milestone 1 needs them.

Milestone 1 takes the rig's clocks and calibration as provided and the sweeps as instantaneous; the
estimating ``compute`` and ``refine`` implementations are milestone 3's (task 23).
"""

from __future__ import annotations

from avis_world.stages.base import BuildContext, Mode, Stage


class TimeSyncProvided(Stage):
    """Every stream is on the pack's time base already (the adapter applied known offsets); keeps each sensor's latency."""

    stage = "time_sync"
    mode = Mode.provided
    method = "the rig's time sources and latencies"

    def run(self, context: BuildContext) -> None:
        context.results[self.stage] = {sensor.id: sensor.latency_s for sensor in context.recording.sensors.values()}


class CalibrationProvided(Stage):
    """The rig's intrinsics and extrinsics as they are."""

    stage = "calibration"
    mode = Mode.provided
    method = "the rig's intrinsics and extrinsics"

    def run(self, context: BuildContext) -> None:
        context.results[self.stage] = dict(context.recording.sensors)


class DeskewInstantaneous(Stage):
    """Every point of a sweep is taken at the sweep's timestamp (04b §2.5's last fallback): nothing to do."""

    stage = "deskew"
    mode = Mode.compute
    method = "sweeps taken as instantaneous"

    def run(self, context: BuildContext) -> None:
        context.results[self.stage] = "instantaneous"
