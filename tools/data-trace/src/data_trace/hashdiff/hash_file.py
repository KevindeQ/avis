"""
Reading a --record-hashes file (design doc 03 §6, 05 §13, 05a §11; apps/shared/application/hash_file.h).

The first line names the process and the format:

    # avis <process> record-hashes 1: run step kind name sequence xxh3

then one line per item, tab-separated: run, step, kind, name, sequence, hash (16 hexadecimal digits). Other lines
starting with # are comments. A tab, line break or backslash in a name is escaped with a backslash.
"""

from dataclasses import dataclass
from pathlib import Path
import re

from data_trace.exceptions import HashFileError

FORMAT_VERSION = 1

_HEADER = re.compile(r"^# avis (?P<process>.+?) record-hashes (?P<version>\d+)(:|$)")
_HASH = re.compile(r"^[0-9a-f]{16}$")
_ESCAPES = {"\\": "\\", "t": "\t", "n": "\n", "r": "\r"}


@dataclass(frozen=True)
class HashLine:
    run: int
    step: int
    kind: str  # reply, stream, sample, request
    name: str
    sequence: int
    hash: str
    line_number: int  # in the file, from 1

    def item(self) -> tuple[int, int, str, str, int]:
        """
        What the line is about, without its hash: two runs' lines at the same place should have the same item
        """
        return self.run, self.step, self.kind, self.name, self.sequence


@dataclass(frozen=True)
class HashFile:
    path: Path
    process: str  # world, driver host, stepper
    lines: list[HashLine]


def read_header(path: Path) -> str | None:
    """
    The process a hash file names in its first line, or None when the file isn't one
    """
    try:
        with open(path, encoding="utf-8", newline="") as file:
            first = file.readline()
    except (OSError, UnicodeDecodeError):
        return None
    match = _HEADER.match(first.rstrip("\r\n"))
    return match.group("process") if match else None


def unescape(name: str) -> str:
    text = []
    escaping = False
    for c in name:
        if escaping:
            if c not in _ESCAPES:
                raise ValueError(f"unknown escape \\{c}")
            text.append(_ESCAPES[c])
            escaping = False
        elif c == "\\":
            escaping = True
        else:
            text.append(c)
    if escaping:
        raise ValueError("a name ends with a backslash")
    return "".join(text)


def _number(text: str, what: str) -> int:
    if not text.isascii() or not text.isdigit():
        raise ValueError(f"{what} '{text}' isn't a number")
    return int(text)


def parse_line(text: str, line_number: int) -> HashLine:
    fields = text.split("\t")
    if len(fields) != 6:
        raise ValueError(f"{len(fields)} fields instead of 6")
    run, step, kind, name, sequence, hash_text = fields
    if not kind:
        raise ValueError("the kind is empty")
    if not _HASH.match(hash_text):
        raise ValueError(f"hash '{hash_text}' isn't 16 hexadecimal digits")
    return HashLine(
        run=_number(run, "run"),
        step=_number(step, "step"),
        kind=kind,
        name=unescape(name),
        sequence=_number(sequence, "sequence"),
        hash=hash_text,
        line_number=line_number,
    )


def read_hash_file(path: Path) -> HashFile:
    """
    The whole file; HashFileError when it isn't a hash file or a line can't be read
    """
    try:
        # newline="": a \r inside a line is the file's, not a line break to translate
        with open(path, encoding="utf-8", newline="") as file:
            text = file.read()
    except UnicodeDecodeError as error:
        raise HashFileError(f"{path}: not UTF-8 text ({error})") from error
    # Only a line feed ends a line: splitlines() would also split at other characters a name may hold
    rows = [row.removesuffix("\r") for row in text.split("\n")]
    if rows and rows[-1] == "":
        rows.pop()
    match = _HEADER.match(rows[0]) if rows else None
    if not match:
        raise HashFileError(f"{path}: not a --record-hashes file (no '# avis <process> record-hashes' first line)")
    version = int(match.group("version"))
    if version != FORMAT_VERSION:
        raise HashFileError(f"{path}: record-hashes format {version}, only {FORMAT_VERSION} is read")

    lines = []
    for index, row in enumerate(rows[1:], start=2):
        if not row or row.startswith("#"):
            continue
        try:
            lines.append(parse_line(row, index))
        except ValueError as error:
            raise HashFileError(f"{path}:{index}: {error}") from error
    return HashFile(path=path, process=match.group("process"), lines=lines)
