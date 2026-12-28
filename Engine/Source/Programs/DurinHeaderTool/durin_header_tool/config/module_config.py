from pathlib import Path
from dataclasses import dataclass, field

from durin_build.descriptor_context import DescriptorContext
from durin_build.module_config import ModuleDependencies, ModuleDescriptor
from .project_config import find_module_owner, get_project_config


# Stores all loaded module configurations
MODULE_CONFIGS: dict[str, "DurinModuleConfig"] = {}
ENABLED_MODULES: dict[tuple[str, str], set[str]] = {}

@dataclass
class DurinModuleConfig:
    module_name: str
    module_dir: Path
    owning_project: str = ""
    owning_plugin: str = ""
    plugin_host: str = "Runtime"
    reflect_headers: list[str] = field(default_factory=list)
    resolved_exports: list[str] | None = None
    _descriptor: ModuleDescriptor | None = field(default=None, kw_only=True)

    @property
    def api_macro(self) -> str:
        return f"{self.module_name.upper()}_API"

    @property
    def descriptor(self) -> ModuleDescriptor:
        # Reflection commands restore only resolved exports and header locations.
        if self._descriptor is None:
            raise ValueError(f"Module '{self.module_name}' has no descriptor in the reflection context.")
        return self._descriptor

    @classmethod
    def from_file(cls, path: Path, owning_project: str = "", *, descriptors: DescriptorContext | None = None) -> "DurinModuleConfig":
        if descriptors is None:
            descriptors = DescriptorContext()
        return cls.from_descriptor(descriptors.load_module(path, owning_project))

    @classmethod
    def from_descriptor(cls, descriptor: ModuleDescriptor) -> "DurinModuleConfig":
        return cls(descriptor.name, descriptor.path.parent, descriptor.owning_project, _descriptor=descriptor)

    def active_dependencies(self) -> ModuleDependencies:
        from durin_header_tool import config as configs
        return self.descriptor.dependencies_for(configs.ARCH)

    def has_export_file(self) -> bool:
        return len(self.reflect_headers) > 0
    
# Load the configuration for a module from a file, and caches it
def _load_module_config_file(
    module_config_file_path: Path, owning_project: str, *, descriptors: DescriptorContext | None = None,
) -> DurinModuleConfig:
    module_config = DurinModuleConfig.from_file(module_config_file_path, owning_project, descriptors=descriptors)
    if module_config.module_name != module_config_file_path.stem:
        raise ValueError(f"{module_config_file_path}: ModuleName mismatch: {module_config_file_path.stem}")
    MODULE_CONFIGS[module_config.module_name] = module_config
    return module_config

def _find_module_config(module_name: str) -> DurinModuleConfig | None:
    module = MODULE_CONFIGS.get(module_name)
    if module is not None:
        return module
    owner = find_module_owner(module_name)
    if owner is None:
        return None
    return _load_module_config_file(owner.module_path(module_name), owner.name)


def get_module_config(module_name: str) -> DurinModuleConfig:
    module = _find_module_config(module_name)
    if module is None:
        raise ValueError(f"Module '{module_name}' not found in any project.")
    return module


def collect_all_dependent_modules(module_name: str, runtime_variant: str | None = None, visited=None) -> set[str]:
    if runtime_variant is None:
        from durin_header_tool import config as configs
        runtime_variant = configs.RUNTIME_VARIANT

    if visited is None:
        visited = set()
    
    if module_name in visited:
        return set()  # Avoid circular dependencies
    
    visited.add(module_name)
    dependencies = get_module_config(module_name).active_dependencies()
    all_deps = set(dependencies.required)

    # Optional dependencies do not enable modules. Once enabled independently by
    # the active runtime variant, however, they are part of the module's real build graph
    # and DHT must parse and track their reflection exports like ordinary deps.
    all_deps.update(
        dep
        for dep in dependencies.optional
        if is_module_enabled_for_active_runtime_variant(dep, runtime_variant)
    )
    
    for dep in all_deps.copy():
        all_deps.update(collect_all_dependent_modules(dep, runtime_variant, visited))
    
    return all_deps


def collect_enabled_modules_for_project(project_name: str, runtime_variant: str) -> set[str]:
    cache_key = (project_name, runtime_variant)
    if cache_key in ENABLED_MODULES:
        return ENABLED_MODULES[cache_key]

    from .project_config import WORKSPACE
    project_config = get_project_config(project_name)
    plugin_roots = [m.module_name for m in MODULE_CONFIGS.values()
                    if m.owning_plugin and (runtime_variant == "DurinEditor" or m.plugin_host != "Editor")]
    # Plugins can enable non-root modules in other projects. Otherwise only the
    # requested project's roots determine its result, even across project edges.
    root_projects = WORKSPACE.projects if plugin_roots else (project_config,)
    enabled_by_project: dict[str, set[str]] = {project.name: set() for project in root_projects}
    visited_modules: set[str] = set()

    def _visit(module_name: str) -> None:
        if module_name in visited_modules:
            return
        visited_modules.add(module_name)

        module_config = get_module_config(module_name)
        owner = module_config.owning_project
        if owner in enabled_by_project:
            enabled_by_project[owner].add(module_name)

        dependencies = module_config.active_dependencies()
        for dep in dependencies.required + dependencies.dynamic:
            _visit(dep)

    roots = [name for project in root_projects for name in project.get_enabled_root_modules(runtime_variant)]
    for root_module in roots + plugin_roots:
        _visit(root_module)

    # Publish only complete results, including projects with no enabled modules.
    for owner, enabled in enabled_by_project.items():
        ENABLED_MODULES[owner, runtime_variant] = enabled
    return ENABLED_MODULES[cache_key]


def is_module_enabled_for_active_runtime_variant(
    module_name: str,
    runtime_variant: str | None = None,
) -> bool:
    if runtime_variant is None:
        from durin_header_tool import config as configs
        runtime_variant = configs.RUNTIME_VARIANT
    module = _find_module_config(module_name)
    return module is not None and module_name in collect_enabled_modules_for_project(
        module.owning_project, runtime_variant
    )


# Collects all the dependencies of the module manifest file that have export files (self included).
def collect_all_dependent_module_with_export_file(module_name: str, runtime_variant: str | None = None) -> list[str]:
    exports = get_module_config(module_name).resolved_exports
    if exports is not None:
        return exports
    modules = collect_all_dependent_modules(module_name, runtime_variant) | {module_name}
    return sorted(name for name in modules if get_module_config(name).has_export_file())

def collect_all_dependent_module_export_files(module_name: str, runtime_variant: str | None = None) -> list[Path]:
    from durin_header_tool.io import path_helper
    deps = collect_all_dependent_module_with_export_file(module_name, runtime_variant)
    return [path_helper.get_module_export_file_path(dep) for dep in deps]
