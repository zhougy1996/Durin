"""Read CMake's unquoted TSV, preserving empty fields, lists and generator expressions."""
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True, slots=True)
class Record:
    path: Path
    line: int
    values: list[str]

    @property
    def tag(self) -> str:
        return self.values[0]

    def error(self, message: str) -> ValueError:
        return ValueError(f"{self.path}:{self.line}: {message}")

    def fields(self, count: int, *, tagged: bool = True) -> list[str]:
        values = self.values[1:] if tagged else self.values
        if len(values) != count:
            label = f"record {self.tag!r}" if tagged else "row"
            unit = "field" if count == 1 else "fields"
            raise self.error(f"{label} expected {count} {unit}, got {len(values)}")
        return values

    def required_value(self) -> str:
        value, = self.fields(1)
        if not value:
            raise self.error(f"Missing {self.tag} value")
        return value


def read_records(path: Path, *, minimum: int = 0) -> list[Record]:
    with path.open(encoding="utf-8-sig") as stream:
        rows = [Record(path, number, line.rstrip("\n").split("\t"))
                for number, line in enumerate(stream, 1)]
    if len(rows) < minimum:
        raise ValueError(f"{path}:{len(rows) + 1}: incomplete header, expected {minimum} rows")
    return rows


def read_preamble(path: Path, count: int) -> tuple[list[str], list[Record]]:
    """Generated inputs store each header field on its own line."""
    rows = read_records(path, minimum=count)
    header = []
    for row in rows[:count]:
        value, = row.fields(1, tagged=False)
        if not value or value == "---":
            raise row.error("Missing header value")
        header.append(value)
    return header, rows[count:]
