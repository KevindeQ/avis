import calendar
from datetime import datetime
from pathlib import Path

from data_trace.exceptions import TimestampError

# Property that carries a record's timestamp (signed 64-bit nanoseconds) on its property bag
TIMESTAMP_PROPERTY = "timestamp_ns"

NANOSECONDS_PER_SECOND = 1_000_000_000
FRACTION_DIGITS = 9


def parse_timestamp_ns(text: str) -> int:
    """
    Parses a KITTI-360 timestamp such as "2013-05-28 08:46:02.491409588" into integer nanoseconds since the Unix
    epoch. The source has no time zone; the date and time are converted as if they were UTC, so the result doesn't
    depend on the machine's time zone or daylight-saving rules. Only differences between timestamps matter.

    The fraction is parsed as an integer: datetime only resolves microseconds, and float seconds would only resolve
    ~240 ns at this magnitude.
    """
    value = text.strip()
    whole, separator, fraction = value.partition(".")

    try:
        date_time = datetime.strptime(whole, "%Y-%m-%d %H:%M:%S")
    except ValueError as ex:
        raise TimestampError(f"Invalid timestamp \"{value}\": expected \"YYYY-MM-DD HH:MM:SS[.fraction]\"") from ex

    if separator:
        if not fraction.isdigit() or len(fraction) > FRACTION_DIGITS:
            raise TimestampError(f"Invalid timestamp \"{value}\": the fraction must be 1 to {FRACTION_DIGITS} digits")
        nanoseconds = int(fraction.ljust(FRACTION_DIGITS, "0"))
    else:
        nanoseconds = 0

    return calendar.timegm(date_time.timetuple()) * NANOSECONDS_PER_SECOND + nanoseconds


def read_timestamps(path: Path) -> list[int]:
    """
    Reads a KITTI-360 timestamps.txt: one timestamp per line, where line i belongs to data file i. Blank lines at the
    end of the file are ignored; a blank line anywhere else is an error, since it would shift every later index.
    """
    with open(path, "r") as file:
        lines = file.read().splitlines()

    while lines and not lines[-1].strip():
        lines.pop()

    timestamps: list[int] = []
    for line_number, line in enumerate(lines, start=1):
        if not line.strip():
            raise TimestampError(f"\"{path.name}\" line {line_number}: blank line")
        try:
            timestamps.append(parse_timestamp_ns(line))
        except TimestampError as ex:
            raise TimestampError(f"\"{path.name}\" line {line_number}: {ex}") from ex

    return timestamps
