from pathlib import Path
from dataclasses import dataclass, field

from durin_build.descriptor_context import DescriptorContext
from durin_build.module_config import ModuleDescriptor
from .project_config import get_project_config, find_module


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
        descriptor = descriptors.load_module(path, owning_project)
        return cls(descriptor.name, descriptor.path.parent, owning_project, _descriptor=descriptor)

    def active_dynamic_dependencies(self) -> tuple[str, ...]:
        from durin_header_tool import config as configs
        return self.descriptor.dynamic_dependencies_for(configs.ARCH)

    def has_export_file(self) -> bool:
        return len(self.reflect_headers) > 0
    
# Load the configuration for a module from a file, and caches it
def _load_module_config_file(
    module_config_file_path: Path, owning_project: str, *, descriptors: DescriptorContext | None = None,
) -> DurinModuleConfig:
    module_config = DurinModuleConfig.from_file(module_config_file_path, owning_project, descriptors=descriptors)
    MODULE_CONFIGS[module_config.module_name] = module_config
    return module_config

# Load the configuration for a module, optionally within a specific project, and caches it
def _load_module_config(module_name: str) -> DurinModuleConfig:
    owning_project_name = find_module(module_name)
    project_config = get_project_config(owning_project_name)
    module_config_path = project_config.module_path(module_name)
    return _load_module_config_file(module_config_path, owning_project=owning_project_name)

# Retrieves the configuration for a module
def get_module_config(module_name: str) -> DurinModuleConfig:
    if module_name in MODULE_CONFIGS:
        module_config = MODULE_CONFIGS[module_name]
        return module_config
    return _load_module_config(module_name)

def collect_all_dependent_modules(module_name: str, runtime_variant: str | None = None, visited=None) -> set[str]:
    if runtime_variant is None:
        from durin_header_tool import config as configs
        runtime_variant = configs.RUNTIME_VARIANT

    if visited is None:
        visited = set()
    
    if module_name in visited:
        return set()  # Avoid circular dependencies
    
    visited.add(module_name)
    descriptor = get_module_config(module_name).descriptor
    all_deps = set(descriptor.private_dependencies + descriptor.public_dependencies)

    # Optional dependencies do not enable modules. Once enabled independently by
    # the active runtime variant, however, they are part of the module's real build graph
    # and DHT must parse and track their reflection exports like ordinary deps.
    optional_deps = descriptor.optional_private_dependencies + descriptor.optional_public_dependencies
    all_deps.update(
        dep
        for dep in optional_deps
        if is_module_enabled_for_active_runtime_variant(dep, runtime_variant)
    )
    
    for dep in all_deps.copy():
        all_deps.update(collect_all_dependent_modules(dep, runtime_variant, visited))
    
    return all_deps


def collect_enabled_modules_for_project(project_name: str, runtime_variant: str) -> set[str]:
    cache_key = (project_name, runtime_variant)
    if cache_key in ENABLED_MODULES:
        return ENABLED_MODULES[cache_key]

    project_config = get_project_config(project_name)
    enabled_modules: set[str] = set()
    visited_modules: set[str] = set()

    def _visit(module_name: str) -> None:
        if module_name in visited_modules:
            return
        visited_modules.add(module_name)

        module_config = get_module_config(module_name)
        if module_config.owning_project == project_name:
            enabled_modules.add(module_name)

        descriptor = module_config.descriptor
        for dep in descriptor.private_dependencies + descriptor.public_dependencies + module_config.active_dynamic_dependencies():
            _visit(dep)

    plugin_roots = [m.module_name for m in MODULE_CONFIGS.values()
                    if m.owning_plugin and (runtime_variant == "DurinEditor" or m.plugin_host != "Editor")]
    # A selected plugin can require an ordinary module that is not itself a
    # project root. Compute its workspace build closure before filtering owners.
    from .project_config import PROJECT_CONFIGS
    root_projects = PROJECT_CONFIGS.values() if plugin_roots else [project_config]
    roots = [name for project in root_projects for name in project.get_enabled_root_modules(runtime_variant)]
    for root_module in roots + plugin_roots:
        _visit(root_module)

    ENABLED_MODULES[cache_key] = enabled_modules
    return enabled_modules


def is_module_enabled_for_active_runtime_variant(
    module_name: str,
    runtime_variant: str | None = None,
) -> bool:
    if runtime_variant is None:
        from durin_header_tool import config as configs
        runtime_variant = configs.RUNTIME_VARIANT
    if module_name not in MODULE_CONFIGS:
        try:
            find_module(module_name)
        except ValueError:
            return False
    owning_project = get_module_config(module_name).owning_project
    return module_name in collect_enabled_modules_for_project(owning_project, runtime_variant)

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
