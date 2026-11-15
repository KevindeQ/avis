import pytest

from data_trace.exceptions import TimestampError
from data_trace.pack.timestamps import parse_timestamp_ns, read_timestamps


def test_parses_nanoseconds_exactly():
    # 2013-05-28 08:46:02 UTC is 1369730762 s after the epoch
    assert parse_timestamp_ns("2013-05-28 08:46:02.491409588") == 1369730762_491409588


def test_consecutive_timestamps_differ_by_the_exact_nanoseconds():
    first = parse_timestamp_ns("2013-05-28 08:46:02.491409588")
    second = parse_timestamp_ns("2013-05-28 08:46:02.501436443")
    assert second - first == 10_026_855


@pytest.mark.parametrize("text, expected", [
    ("1970-01-01 00:00:00", 0),
    ("1970-01-01 00:00:01.5", 1_500_000_000),
    ("1970-01-01 00:00:00.000000001", 1),
    ("  1970-01-01 00:00:00.25\n", 250_000_000),
])
def test_fraction_is_optional_and_padded(text, expected):
    assert parse_timestamp_ns(text) == expected


@pytest.mark.parametrize("text", [
    "",
    "2013-05-28",
    "2013-05-28T08:46:02.1",
    "2013-05-28 08:46:02.",
    "2013-05-28 08:46:02.1234567890",
    "2013-05-28 08:46:02.12a",
])
def test_rejects_malformed_timestamps(text):
    with pytest.raises(TimestampError):
        parse_timestamp_ns(text)


def test_reads_one_timestamp_per_line_and_ignores_trailing_blank_lines(tmp_path):
    path = tmp_path / "timestamps.txt"
    path.write_text("1970-01-01 00:00:00.1\n1970-01-01 00:00:00.2\n\n\n")

    assert read_timestamps(path) == [100_000_000, 200_000_000]


def test_rejects_a_blank_line_inside_the_file(tmp_path):
    path = tmp_path / "timestamps.txt"
    path.write_text("1970-01-01 00:00:00.1\n\n1970-01-01 00:00:00.2\n")

    with pytest.raises(TimestampError, match="line 2"):
        read_timestamps(path)


def test_reports_the_line_of_a_malformed_timestamp(tmp_path):
    path = tmp_path / "timestamps.txt"
    path.write_text("1970-01-01 00:00:00.1\nnot a timestamp\n")

    with pytest.raises(TimestampError, match="line 2"):
        read_timestamps(path)
