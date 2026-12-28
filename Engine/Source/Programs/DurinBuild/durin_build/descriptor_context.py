"""Descriptor snapshots shared by the readers of one build invocation."""
from __future__ import annotations

from dataclasses import dataclass
from functools import cached_property
from pathlib import Path
from typing import TYPE_CHECKING, Any

from .json_contract import SCHEMA_DIR, decode_json, decode_json_contract, read_json_text, validate_json_contract
from .project_config import PROJECT_SCHEMA, ProjectDescriptor

if TYPE_CHECKING:
    from .module_config import ModuleDescriptor


def fingerprint(text: bytes) -> str:
    value = 14695981039346656037
    for byte in text:
        value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
    return f"{value:016x}"


@dataclass(frozen=True)
class DescriptorDocument:
    raw: bytes
    data: Any

    @cached_property
    def fingerprint(self) -> str:
        return fingerprint(self.raw)


class DescriptorContext:
    """Share documents as read-only data. Selection and graph state stay with callers."""

    def __init__(self, *, schema_directory: Path = SCHEMA_DIR) -> None:
        self._schemas = schema_directory.resolve()
        self._documents: dict[Path, DescriptorDocument] = {}
        self._projects: dict[Path, ProjectDescriptor] = {}
        self._modules: dict[tuple[Path, str], ModuleDescriptor] = {}

    @property
    def schema_directory(self) -> Path:
        return self._schemas

    def load_project(self, path: Path) -> ProjectDescriptor:
        path = path.resolve()
        if path not in self._projects:
            document = self._read(path, self._schemas / PROJECT_SCHEMA, "Project descriptor")
            self._projects[path] = ProjectDescriptor.from_data(
                path, document.data, source_text=document.raw.decode("utf-8"),
            )
        return self._projects[path]

    def load_module(self, path: Path, owning_project: str) -> ModuleDescriptor:
        # Workspace membership only needs projects, so keep module inputs off its CMake edge.
        from .module_config import MODULE_SCHEMA, ModuleDescriptor

        path = path.resolve()
        key = (path, owning_project)
        if key not in self._modules:
            document = self._read(path, self._schemas / MODULE_SCHEMA, "Module descriptor")
            self._modules[key] = ModuleDescriptor.from_data(path, document.data, owning_project)
        return self._modules[key]

    def read(self, path: Path, *, schema_path: Path | None = None) -> DescriptorDocument:
        return self._read(path.resolve(), schema_path, "Descriptor")

    def _read(self, path: Path, schema_path: Path | None, label: str) -> DescriptorDocument:
        if path not in self._documents:
            if schema_path is None:
                # The plugin resolver provides its own path and dependency diagnostics.
                raw = path.read_bytes()
                value = decode_json(raw.decode("utf-8"))
            else:
                text = read_json_text(path, label=label)
                raw = text.encode("utf-8")
                value = decode_json_contract(text, label=label, source=f'"{path}"')
            self._documents[path] = DescriptorDocument(raw, value)

        document = self._documents[path]
        # A plugin may have read this file before DHT requests schema validation.
        if schema_path is not None:
            validate_json_contract(document.data, label=label, source=f'"{path}"', schema_path=schema_path)
        return document
