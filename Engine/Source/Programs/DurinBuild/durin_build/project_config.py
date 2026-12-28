"""Project semantics shared by consumers of schema-validated .dproject documents."""
from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterable, Mapping

from .identifiers import is_identifier_list


PROJECT_SCHEMA = "durin-project.schema.json"


def read_plugin_dependencies(data: dict, path: Path) -> tuple[str, ...]:
    names = data.get("PluginDependencies", [])
    if not is_identifier_list(names):
        raise ValueError(f"{path}: invalid PluginDependencies identifier list")
    return tuple(names)


def _unique_names(names: Iterable[str], path: Path, label: str) -> None:
    seen = set()
    for name in names:
        key = name.casefold()
        if key in seen:
            raise ValueError(f'Descriptor "{path}" contains duplicate {label} "{name}".')
        seen.add(key)


@dataclass(frozen=True)
class ProjectRuntimeVariantDescriptor:
    modules: tuple[str, ...] = ()


@dataclass(frozen=True)
class ProjectDescriptor:
    name: str
    path: Path
    module_dirs: Mapping[str, str] = field(default_factory=dict)
    base_modules: tuple[str, ...] = ()
    extra_modules: Mapping[str, ProjectRuntimeVariantDescriptor] = field(default_factory=dict)
    native_test_root: Path | None = None
    plugin_dependencies: tuple[str, ...] = ()

    source_text: str = field(default="", repr=False, compare=False, kw_only=True)

    @property
    def project_dir(self) -> Path:
        return self.path.parent

    def module_path(self, name: str) -> Path:
        return self.project_dir / self.module_dirs[name] / f"{name}.dmodule"

    def get_enabled_root_modules(self, runtime_variant: str) -> list[str]:
        extra = self.extra_modules.get(runtime_variant)
        roots = dict.fromkeys(self.base_modules + (extra.modules if extra else ()))
        self._validate_roots(roots, runtime_variant)
        return list(roots)

    def validate_all_root_modules(self) -> None:
        """Check every declaration, including projects with no runtime variants."""
        self._validate_roots(self.base_modules)
        for variant, extra in self.extra_modules.items():
            self._validate_roots(extra.modules, variant)

    def _validate_roots(self, roots: Iterable[str], runtime_variant: str | None = None) -> None:
        for name in roots:
            if name not in self.module_dirs:
                context = "in BaseModules" if runtime_variant is None else f"for runtime variant '{runtime_variant}'"
                raise ValueError(
                    f"Project '{self.name}' does not define root module '{name}' {context}."
                )

    @classmethod
    def from_data(cls, path: Path, data: dict, *, source_text: str = "") -> ProjectDescriptor:
        directories = dict(data.get("ModuleDirs", {}))
        _unique_names(directories, path, "module name")
        # An explicit empty list disables implicit roots.
        base = tuple(data.get("BaseModules", directories))
        _unique_names(base, path, "BaseModules entry")
        variants = data.get("ExtraModules", {})
        _unique_names(variants, path, "runtime variant")
        extras = {}
        for name, options in variants.items():
            modules = tuple(options.get("Modules", ()))
            _unique_names(modules, path, f"ExtraModules.{name}.Modules entry")
            extras[name] = ProjectRuntimeVariantDescriptor(modules)

        relative = data.get("Tests", {}).get("Native", {}).get("Root")
        root = (path.parent / relative).resolve() if relative else None
        if root and (Path(relative).is_absolute() or root == path.parent
                     or not root.is_relative_to(path.parent)
                     or any(c in relative for c in (';', '$', '"', '\n', '\r', ']'))):
            raise ValueError(f'Descriptor "{path}" Tests.Native.Root must be a contained relative directory.')

        return cls(
            name=data["ProjectName"], path=path, module_dirs=directories, source_text=source_text,
            base_modules=base, extra_modules=extras, native_test_root=root,
            plugin_dependencies=read_plugin_dependencies(data, path),
        )
