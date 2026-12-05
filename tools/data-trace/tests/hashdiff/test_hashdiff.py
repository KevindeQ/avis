from pathlib import Path

import pytest

from data_trace.exceptions import HashFileError
from data_trace.hashdiff.compare import (
    SAMPLE_NOTE,
    DifferenceKind,
    SampleMode,
    compare_runs,
    format_comparison,
)
from data_trace.hashdiff.hash_file import read_hash_file, read_header, unescape
from data_trace.hashdiff.main import EXIT_DIFFERENT, EXIT_ERROR, EXIT_IDENTICAL, run

HEADER = "# avis {process} record-hashes 1: run step kind name sequence xxh3\n"


def hash_of(value: int) -> str:
    return f"{value:016x}"


def world_lines(steps: int = 3) -> list[str]:
    """
    A World's lines in 05 §13's order: samples, stream messages, requests, then the step_result
    """
    lines = []
    for step in range(steps):
        lines.append(f"1\t{step}\tsample\thost-a/roof_lidar\t{step}\t{hash_of(0x1000 + step)}")
        lines.append(f"1\t{step}\tstream\ttransform\t{2 * step}\t{hash_of(0x2000 + step)}")
        lines.append(f"1\t{step}\tstream\tobjects/host-a\t{2 * step + 1}\t{hash_of(0x3000 + step)}")
        lines.append(f"1\t{step}\treply\tstep_result\t{step}\t{hash_of(0x4000 + step)}")
    return lines


def host_lines(steps: int = 3) -> list[str]:
    lines = []
    for step in range(steps):
        lines.append(f"1\t{step}\treply\tadvance\t{step}\t{hash_of(0x5000 + step)}")
        lines.append(f"1\t{step}\tsample\troof_lidar\t{step}\t{hash_of(0x1000 + step)}")
        lines.append(f"1\t{step}\treply\tobserve\t{step}\t{hash_of(0x6000 + step)}")
    return lines


def write_hashes(path: Path, process: str, lines: list[str]) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="") as file:
        file.write(HEADER.format(process=process))
        file.writelines(line + "\n" for line in lines)
    return path


def write_run(directory: Path, world: list[str], host: list[str]) -> Path:
    write_hashes(directory / "world.hashes", "world", world)
    write_hashes(directory / "host-a.hashes", "driver host", host)
    (directory / "world.log").write_text("not a hash file\n", encoding="utf-8")
    return directory


def replace_hash(lines: list[str], index: int, value: int) -> list[str]:
    changed = list(lines)
    fields = changed[index].split("\t")
    fields[5] = hash_of(value)
    changed[index] = "\t".join(fields)
    return changed


def test_reads_a_hash_file(tmp_path):
    path = write_hashes(
        tmp_path / "world.hashes",
        "world",
        ["# a comment", "1\t0\tstream\tweird\\tname\\\\x\t7\t00000000000000ff", ""],
    )

    assert read_header(path) == "world"
    file = read_hash_file(path)
    assert file.process == "world"
    assert len(file.lines) == 1
    line = file.lines[0]
    assert (line.run, line.step, line.kind, line.name, line.sequence, line.hash) == (
        1,
        0,
        "stream",
        "weird\tname\\x",
        7,
        "00000000000000ff",
    )
    assert line.line_number == 3


def test_a_process_name_with_a_space(tmp_path):
    path = write_hashes(tmp_path / "host.hashes", "driver host", host_lines(1))
    assert read_hash_file(path).process == "driver host"


@pytest.mark.parametrize(
    "line",
    [
        "1\t0\tstream\ttransform\t0",  # five fields
        "1\t0\tstream\ttransform\t0\tnot-a-hash-at-all",
        "1\tx\tstream\ttransform\t0\t0000000000000000",
        "1\t0\t\ttransform\t0\t0000000000000000",
        "1\t0\tstream\tbad\\q\t0\t0000000000000000",
    ],
)
def test_a_line_that_cant_be_read(tmp_path, line):
    path = write_hashes(tmp_path / "world.hashes", "world", [line])
    with pytest.raises(HashFileError, match=r"world\.hashes:2:"):
        read_hash_file(path)


def test_a_file_without_the_header(tmp_path):
    path = tmp_path / "world.hashes"
    path.write_text("1\t0\treply\tstep_result\t0\t0000000000000000\n", encoding="utf-8")
    assert read_header(path) is None
    with pytest.raises(HashFileError, match="not a --record-hashes file"):
        read_hash_file(path)


def test_another_format_version(tmp_path):
    path = tmp_path / "world.hashes"
    path.write_text("# avis world record-hashes 2: run step kind name sequence xxh3\n", encoding="utf-8")
    with pytest.raises(HashFileError, match="format 2"):
        read_hash_file(path)


def test_unescape():
    assert unescape(r"a\\b\tc\nd\re") == "a\\b\tc\nd\re"
    with pytest.raises(ValueError):
        unescape("trailing\\")


def test_identical_runs(tmp_path):
    a = write_run(tmp_path / "a", world_lines(), host_lines())
    b = write_run(tmp_path / "b", world_lines(), host_lines())

    comparisons = compare_runs(a, b)

    assert [comparison.label for comparison in comparisons] == [
        "driver host (host-a.hashes)",
        "world (world.hashes)",
    ]
    assert all(comparison.identical() for comparison in comparisons)
    assert format_comparison(comparisons[1]) == ["world (world.hashes): identical (12 lines over 3 steps)"]
    assert run([str(a), str(b)]) == EXIT_IDENTICAL

    one = write_hashes(tmp_path / "one.hashes", "stepper", world_lines(1)[3:])
    [comparison] = compare_runs(one, one)
    assert format_comparison(comparison) == ["stepper: identical (1 line over 1 step)"]


def test_two_files(tmp_path):
    a = write_hashes(tmp_path / "a.hashes", "stepper", world_lines())
    b = write_hashes(tmp_path / "b.hashes", "stepper", world_lines())

    [comparison] = compare_runs(a, b)
    assert comparison.label == "stepper"
    assert comparison.identical()


def test_a_differing_stream_message(tmp_path):
    world_b = replace_hash(world_lines(), 6, 0xBAD)  # step 1's objects/host-a
    a = write_run(tmp_path / "a", world_lines(), host_lines())
    b = write_run(tmp_path / "b", world_b, host_lines())

    comparisons = {comparison.label: comparison for comparison in compare_runs(a, b)}

    assert comparisons["driver host (host-a.hashes)"].identical()
    world = comparisons["world (world.hashes)"]
    difference = world.difference
    assert difference.kind == DifferenceKind.HASH
    assert (difference.a.step, difference.a.kind, difference.a.name) == (1, "stream", "objects/host-a")
    assert difference.b.hash == hash_of(0xBAD)
    report = format_comparison(world)
    assert report[0] == "world (world.hashes): differs at run 1, step 1"
    assert report[1] == f"  a: stream message 'objects/host-a' (sequence 3): {hash_of(0x3001)}, line 8"
    assert report[2] == f"  b: stream message 'objects/host-a' (sequence 3): {hash_of(0xBAD)}, line 8"
    assert SAMPLE_NOTE.strip() not in "\n".join(report)
    assert run([str(a), str(b)]) == EXIT_DIFFERENT


def test_only_the_first_difference_is_reported(tmp_path):
    world_b = replace_hash(replace_hash(world_lines(), 11, 0xBAD), 3, 0xBAD)
    a = write_hashes(tmp_path / "a.hashes", "world", world_lines())
    b = write_hashes(tmp_path / "b.hashes", "world", world_b)

    [comparison] = compare_runs(a, b)
    assert (comparison.difference.a.step, comparison.difference.a.kind) == (0, "reply")
    assert comparison.difference.a.name == "step_result"


def test_a_differing_sample_says_so(tmp_path):
    host_b = replace_hash(host_lines(), 4, 0xBAD)  # step 1's sample
    a = write_hashes(tmp_path / "a.hashes", "driver host", host_lines())
    b = write_hashes(tmp_path / "b.hashes", "driver host", host_b)

    [comparison] = compare_runs(a, b)
    assert comparison.difference.a.kind == "sample"
    report = format_comparison(comparison)
    assert report[1].startswith("  a: sample 'roof_lidar' (sequence 1)")
    assert report[-1] == f"  {SAMPLE_NOTE}"


def test_ignoring_samples(tmp_path):
    host_b = replace_hash(host_lines(), 4, 0xBAD)
    a = write_hashes(tmp_path / "a.hashes", "driver host", host_lines())
    b = write_hashes(tmp_path / "b.hashes", "driver host", host_b)

    [comparison] = compare_runs(a, b, SampleMode.IGNORE)
    assert comparison.identical()
    assert comparison.compared == 6
    assert format_comparison(comparison) == ["driver host: identical (6 lines over 3 steps; samples ignored)"]
    assert run([str(a), str(b), "--camera-and-lidar", "ignore"]) == EXIT_IDENTICAL
    assert run([str(a), str(b), "--camera-and-lidar", "compare"]) == EXIT_DIFFERENT

    # What follows a sample is still compared
    host_c = replace_hash(host_lines(), 5, 0xBAD)  # step 1's observe
    c = write_hashes(tmp_path / "c.hashes", "driver host", host_c)
    [comparison] = compare_runs(a, c, SampleMode.IGNORE)
    assert comparison.difference.a.name == "observe"


def test_different_items(tmp_path):
    world_b = world_lines()
    del world_b[5]  # step 1's transform: the objects message comes where it was
    a = write_hashes(tmp_path / "a.hashes", "world", world_lines())
    b = write_hashes(tmp_path / "b.hashes", "world", world_b)

    [comparison] = compare_runs(a, b)
    difference = comparison.difference
    assert difference.kind == DifferenceKind.ITEM
    assert (difference.a.name, difference.b.name) == ("transform", "objects/host-a")
    report = format_comparison(comparison)
    assert report[0] == "world: differs at run 1, step 1"
    assert report[1] == "  the runs have different items here:"


def test_a_run_that_ends_early(tmp_path):
    a = write_hashes(tmp_path / "a.hashes", "world", world_lines(3))
    b = write_hashes(tmp_path / "b.hashes", "world", world_lines(2))

    [comparison] = compare_runs(a, b)
    difference = comparison.difference
    assert difference.kind == DifferenceKind.B_ENDS
    assert difference.b is None
    assert difference.a.step == 2
    report = format_comparison(comparison)
    assert report[0] == "world: differs at run 1, step 2"
    assert report[1] == "  run b ends here; run a goes on with:"

    [comparison] = compare_runs(b, a)
    assert comparison.difference.kind == DifferenceKind.A_ENDS


def test_another_run_number(tmp_path):
    world_b = [line.replace("1\t2\t", "2\t2\t", 1) if line.startswith("1\t2\t") else line for line in world_lines()]
    a = write_hashes(tmp_path / "a.hashes", "world", world_lines())
    b = write_hashes(tmp_path / "b.hashes", "world", world_b)

    [comparison] = compare_runs(a, b)
    assert comparison.difference.kind == DifferenceKind.ITEM
    assert (comparison.difference.a.run, comparison.difference.b.run) == (1, 2)


def test_a_process_in_one_run_only(tmp_path):
    a = write_run(tmp_path / "a", world_lines(), host_lines())
    b = tmp_path / "b"
    write_hashes(b / "world.hashes", "world", world_lines())

    comparisons = {comparison.label: comparison for comparison in compare_runs(a, b)}
    host = comparisons["driver host (host-a.hashes)"]
    assert not host.identical()
    assert format_comparison(host)[0].startswith("driver host (host-a.hashes): only in run a")
    assert comparisons["world (world.hashes)"].identical()
    assert run([str(a), str(b)]) == EXIT_DIFFERENT


def test_errors(tmp_path, capsys):
    a = write_hashes(tmp_path / "a.hashes", "world", world_lines())
    b = write_hashes(tmp_path / "b.hashes", "stepper", world_lines())
    empty = tmp_path / "empty"
    empty.mkdir()

    with pytest.raises(HashFileError, match="world's hash file"):
        compare_runs(a, b)
    with pytest.raises(HashFileError, match="two hash files or two directories"):
        compare_runs(a, empty)
    with pytest.raises(HashFileError, match="no --record-hashes files"):
        compare_runs(empty, empty)

    assert run([str(a), str(tmp_path / "missing")]) == EXIT_ERROR
    assert "Could not find run" in capsys.readouterr().err
    assert run([str(a), str(b)]) == EXIT_ERROR
