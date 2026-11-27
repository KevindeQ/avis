"""Textures (04b §8.1) are milestone 2's (task 22); milestone 1's worlds are untextured."""

from __future__ import annotations

from avis_world.stages.base import BuildContext, Mode, Stage


class TexturesOff(Stage):
    stage = "textures"
    mode = Mode.off
    method = "untextured mesh, coloured by class"

    def run(self, context: BuildContext) -> None:
        context.results[self.stage] = None
