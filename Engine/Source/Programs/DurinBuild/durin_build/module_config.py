"""Module declarations from schema-validated .dmodule documents."""
from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
from typing import Mapping

from .identifiers import is_identifier


MODULE_SCHEMA = "durin-module.schema.json"


@dataclass(frozen=True)
class ModuleDependencies:
    required: tuple[str, ...] = ()
    optional: tuple[str, ...] = ()
    dynamic: tuple[str, ...] = ()


@dataclass(frozen=True)
class ModuleDescriptor:
    name: str
    path: Path
    owning_project: str
    link_type: str = "Shared"
    pch: str = "Self"
    private_dependencies: tuple[str, ...] = ()
    public_dependencies: tuple[str, ...] = ()
    optional_private_dependencies: tuple[str, ...] = ()
    optional_public_dependencies: tuple[str, ...] = ()
    dynamic_dependencies: Mapping[str, tuple[str, ...]] = field(default_factory=dict)
    runtime_files: tuple[Mapping[str, str], ...] = ()

    @property
    def dependencies(self) -> tuple[str, ...]:
        """All declared references, including platforms other than the current host."""
        deps = self.dependencies_for(None)
        return deps.required + deps.optional + deps.dynamic

    def dynamic_dependencies_for(self, platform: str | None) -> tuple[str, ...]:
        if platform is None:
            return tuple(dict.fromkeys(dep for deps in self.dynamic_dependencies.values() for dep in deps))
        return self.dynamic_dependencies.get("All", ()) + self.dynamic_dependencies.get(platform, ())

    def dependencies_for(self, platform: str | None) -> ModuleDependencies:
        """Select All plus the target platform, or every declaration for validation with None."""
        return ModuleDependencies(
            required=self.private_dependencies + self.public_dependencies,
            optional=self.optional_private_dependencies + self.optional_public_dependencies,
            dynamic=self.dynamic_dependencies_for(platform),
        )

    @classmethod
    def from_data(cls, path: Path, data: dict, owning_project: str) -> ModuleDescriptor:
        def dependencies(key: str) -> tuple[str, ...]:
            names = tuple(data.get(key, ()))
            seen = set()
            for name in names:
                if not is_identifier(name):
                    raise ValueError(f'Descriptor "{path}" field "{key}" contains invalid identifier "{name}".')
                folded = name.casefold()
                if folded in seen:
                    raise ValueError(f'Descriptor "{path}" field "{key}" contains duplicate "{name}".')
                seen.add(folded)
            return names

        return cls(
            name=data["ModuleName"],
            path=path,
            owning_project=owning_project,
            link_type=data.get("LinkType", "Shared"),
            pch=data.get("PCH", "Self"),
            private_dependencies=dependencies("PrivateDependencies"),
            public_dependencies=dependencies("PublicDependencies"),
            optional_private_dependencies=dependencies("OptionalPrivateDependencies"),
            optional_public_dependencies=dependencies("OptionalPublicDependencies"),
            dynamic_dependencies={
                platform: tuple(names)
                for platform, names in data.get("DynamicDependencies", {}).items()
            },
            runtime_files=tuple(data.get("RuntimeFiles", ())),
        )
