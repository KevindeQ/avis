from argparse import Namespace
from pathlib import Path

import pytest
import yaml

from test_format_pack import read_pack

from data_trace.exceptions import ConfigurationError
from data_trace.pack.pack_command import PackCommand


def oxts_line(lat: float) -> str:
    # 25 floating-point fields, then 5 integers: the OXTS reader's 30 space-separated values
    return " ".join([str(lat)] + ["0.0"] * 24 + ["0"] * 5)


def write_sequence(root: Path, file_indices: list[int], timestamp_lines: list[str]):
    data = root / "oxts" / "data"
    data.mkdir(parents=True)
    for index in file_indices:
        (data / f"{index:010d}.txt").write_text(oxts_line(lat=float(index)))
    (root / "oxts" / "timestamps.txt").write_text("\n".join(timestamp_lines) + "\n")


def write_config(root: Path, output: Path, timestamps: str | None = "oxts/timestamps.txt") -> Path:
    stream = {
        "name": "Position",
        "files": ["oxts/data/*.txt"],
        "input_format": "oxts",
        "type_declaration": "gps",
        "mapping": {"x": "lat", "y": "lon", "z": "alt"},
    }
    if timestamps is not None:
        stream["timestamps"] = timestamps

    config = {"pack": {"definitions": [{
        "name": "Test",
        "root_directory": str(root),
        "output": str(output),
        "output_format": "pack",
        "output_format_arguments": {"page_size": 4096},
        "data_streams": [stream],
    }]}}
    path = root / "pack.yaml"
    path.write_text(yaml.safe_dump(config))
    return path


def run_pack(config: Path) -> int:
    return PackCommand().run(Namespace(config=str(config)))


def test_matches_timestamps_by_file_number(tmp_path):
    # File 1 is missing: file 2 must still get line 3's timestamp, not line 2's
    write_sequence(tmp_path, file_indices=[0, 2], timestamp_lines=[
        "1970-01-01 00:00:00.000000010",
        "1970-01-01 00:00:00.000000020",
        "1970-01-01 00:00:00.000000030",
    ])
    output = tmp_path / "out.bin"

    assert run_pack(write_config(tmp_path, output)) == 0

    records = read_pack(output)["streams"][0]["records"]
    assert [(timestamp, lat) for timestamp, lat, _, _ in records] == [(10, 0.0), (30, 2.0)]


def test_file_without_a_timestamp_line_stops_the_pack(tmp_path):
    write_sequence(tmp_path, file_indices=[0, 1], timestamp_lines=["1970-01-01 00:00:00.1"])
    output = tmp_path / "out.bin"

    run_pack(write_config(tmp_path, output))

    assert not output.exists()


def test_data_stream_without_timestamps_key_is_a_configuration_error(tmp_path):
    write_sequence(tmp_path, file_indices=[0], timestamp_lines=["1970-01-01 00:00:00.1"])

    with pytest.raises(ConfigurationError, match="timestamps"):
        run_pack(write_config(tmp_path, tmp_path / "out.bin", timestamps=None))


def test_missing_timestamps_file_stops_the_pack(tmp_path):
    write_sequence(tmp_path, file_indices=[0], timestamp_lines=["1970-01-01 00:00:00.1"])
    output = tmp_path / "out.bin"

    run_pack(write_config(tmp_path, output, timestamps="oxts/missing.txt"))

    assert not output.exists()
