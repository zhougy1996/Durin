from __future__ import annotations

from dataclasses import dataclass
from enum import Enum
from pathlib import Path


class ModuleKind(str, Enum):
    RUNTIME = "runtime"
    EDITOR = "editor"
    DEVELOPER = "developer"


class LinkType(str, Enum):
    SHARED = "shared"
    STATIC = "static"


@dataclass(frozen=True)
class ModuleCreationRequest:
    create_name: str
    project_path: Path | None = None
    destination_path: Path | None = None
    module_kind: ModuleKind = ModuleKind.RUNTIME
    link_type: LinkType = LinkType.SHARED
    pch: str = ""
    public_dependencies: tuple[str, ...] = ()
    private_dependencies: tuple[str, ...] = ()
    optional_public_dependencies: tuple[str, ...] = ()
    optional_private_dependencies: tuple[str, ...] = ()
    enablements: tuple[str, ...] | None = None
    dry_run: bool = False

    @property
    def effective_enablements(self) -> tuple[str, ...]:
        if self.enablements is not None:
            return self.enablements
        return ("base",) if self.module_kind is ModuleKind.RUNTIME else ("DurinEditor",)


@dataclass(frozen=True)
class ProjectCreationRequest:
    create_name: str
    destination_path: Path | None = None
    dry_run: bool = False


CreationRequest = ModuleCreationRequest | ProjectCreationRequest
