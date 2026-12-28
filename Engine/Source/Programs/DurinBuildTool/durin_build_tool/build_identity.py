"""Shared identity prefix of Game receipts and plugin inventories."""
from pathlib import Path
from typing import NamedTuple

from .cmake_records import Record, read_preamble


class BuildIdentity(NamedTuple):
    # The field order is also the wire order in both CMake graphs and generated inputs.
    EngineBuild: str
    Platform: str
    Architecture: str
    Configuration: str
    RuntimeVariant: str
    ToolchainABI: str

    def validate(self, path: Path, *, game: bool, planning: bool) -> None:
        def invalid(field: str) -> ValueError:
            line = 1 if planning else self._fields.index(field) + 1
            label = "Unsupported receipt target" if game else "Invalid plugin identity"
            return ValueError(f"{path}:{line}: {label}: {field}={getattr(self, field)!r}")

        for field, value in self._asdict().items():
            if not value or value == "---":
                raise invalid(field)
        configurations = ("Debug", "Release") if game else ("Debug", "Release", "Shipping")
        if self.Configuration not in configurations and not (planning and self.Configuration == "$<CONFIG>"):
            raise invalid("Configuration")
        variants = ("DurinGame",) if game else ("DurinGame", "DurinEditor")
        if self.RuntimeVariant not in variants:
            raise invalid("RuntimeVariant")
        if game:
            if self.Platform not in ("Win64", "MacOS"):
                raise invalid("Platform")
            expected = ("AMD64", "x86_64", "x64") if self.Platform == "Win64" else ("arm64",)
            if self.Architecture not in expected:
                raise invalid("Architecture")

    def manifest(self, core_sha: str | None) -> dict[str, str]:
        result = self._asdict()
        if core_sha:
            result["EngineBuild"] += ":" + core_sha
        return result


def graph_identity(header: Record, *, game: bool) -> tuple[BuildIdentity, list[str]]:
    size = len(BuildIdentity._fields)
    values = header.fields(size + (4 if game else 0), tagged=False)
    identity = BuildIdentity(*values[:size])
    identity.validate(header.path, game=game, planning=True)
    return identity, values[size:]


def read_identity(inputs: Path, *, game: bool) -> tuple[BuildIdentity, str | None, list[Record]]:
    size = len(BuildIdentity._fields)
    values, rows = read_preamble(inputs, size + (1 if game else 0))
    identity = BuildIdentity(*values[:size])
    identity.validate(inputs, game=game, planning=False)
    return identity, values[size] if game else None, rows
