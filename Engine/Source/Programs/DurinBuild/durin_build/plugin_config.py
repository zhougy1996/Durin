"""Source-plugin metadata resolution, shared by DHT and DevTool (no build side effects)."""
from __future__ import annotations

import json
from dataclasses import dataclass, field
from pathlib import Path
from typing import Literal, Mapping

from .descriptor_context import DescriptorContext, fingerprint
from .identifiers import is_identifier, is_identifier_list
from .json_contract import DuplicateJsonKeyError
from .module_config import ModuleDependencies, ModuleDescriptor
from .project_config import ProjectDescriptor

_VARIANTS = ("DurinEditor", "DurinGame")
_Host = Literal["Runtime", "Editor"]
_Phase = Literal["Providers", "EngineReady", "EditorReady"]
PHASES: tuple[_Phase, ...] = ("Providers", "EngineReady", "EditorReady")


def canonical(value) -> str:
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False)


def plugin_overrides(value, descriptor) -> dict[str, bool]:
    if not isinstance(value, dict):
        raise ValueError(f"{descriptor}: Plugins must be an object")
    seen = set()
    for key, enabled in value.items():
        if not is_identifier(key) or type(enabled) is not bool or key.lower() in seen:
            raise ValueError(f"{descriptor}: invalid or duplicate override {key}")
        seen.add(key.lower())
    return dict(value)


@dataclass(frozen=True)
class PluginBuildModule:
    descriptor: ModuleDescriptor
    plugin: str
    host: str
    phase: str

    def to_manifest(self) -> dict[str, str]:
        return dict(Name=self.descriptor.name, Owner=self.plugin, Host=self.host, Phase=self.phase)


@dataclass(frozen=True)
class PluginBuildResult:
    modules: tuple[PluginBuildModule, ...]
    has_plugins: bool
    inputs: Mapping[str, str]
    locations: Mapping[str, Path]
    discovery_directories: tuple[Path, ...]
    plugin_descriptors: tuple[Path, ...]

    def to_catalog(self) -> dict:
        """Only portable module metadata and input hashes belong in PluginCatalog.json."""
        return dict(
            Modules=[module.to_manifest() for module in self.modules],
            Inputs=[dict(Path=key, Hash=self.inputs[key]) for key in sorted(self.inputs)],
        )


def enumerate_plugin_build(engine_root, project_file, **kwargs) -> PluginBuildResult:
    """Enumerate all discovered target-compatible plugins without reading startup choices."""
    return _resolve_plugins(engine_root, project_file, build_catalog=True, **kwargs)


def resolve_plugins(engine_root, project_file, **kwargs):
    """Resolve one project's startup selection."""
    return _resolve_plugins(engine_root, project_file, **kwargs)


def workspace_plugin_descriptors(engine_root: Path, projects, descriptors: DescriptorContext) -> tuple[Path, ...]:
    """Collect plugin and module declarations without selecting a host or loading module files."""
    paths = set()
    for project in projects:
        discovery = _PluginDiscovery(platform=None, build_catalog=False, descriptor_context=descriptors)
        discovery.load_plugins(engine_root, project)
        paths.update(discovery.plugin_descriptors())
    return tuple(sorted(paths))


def declared_plugin_modules(
    engine_root: Path, project: ProjectDescriptor, *, descriptor_context: DescriptorContext,
) -> tuple[str, ...]:
    """Direct providers only, across all platforms and hosts. No startup or module files."""
    required = {name.lower() for name in project.plugin_dependencies}
    if not required:
        return ()
    discovery = _PluginDiscovery(platform=None, build_catalog=False, descriptor_context=descriptor_context)
    discovery.load_plugins(engine_root.resolve(), project)
    return tuple(mod.name for mod in discovery.modules.values() if mod.plugin.lower() in required)


def _resolve_plugins(engine_root: Path, project_file: Path, *, platform="Win64",
                    runtime_variant="DurinEditor", project_files=(), build_catalog=False,
                    descriptor_context: DescriptorContext | None = None):
    """Share discovery and graph checks between build enumeration and startup selection."""
    if runtime_variant not in _VARIANTS or not is_identifier(platform):
        raise ValueError("invalid target")
    engine_root, project_file = Path(engine_root).resolve(), Path(project_file).resolve()
    discovery = _PluginDiscovery(platform, build_catalog, descriptor_context)
    discovery.load_projects(engine_root, project_file, project_files)
    discovery.load_plugins(engine_root, discovery.projects[project_file])
    selection = _select_plugins(discovery, project_file)
    modules = _validate_modules(discovery, selection.selected, engine_root, project_file, runtime_variant)
    result = PluginBuildResult(
        modules=tuple(modules),
        has_plugins=bool(discovery.plugins),
        inputs=discovery.inputs,
        locations=discovery.locations,
        discovery_directories=tuple(sorted(discovery.discovery_directories)),
        plugin_descriptors=discovery.plugin_descriptors(),
    )
    if build_catalog:
        return result
    return _startup_manifest(result, selection, platform, runtime_variant), result.locations


def _fail(path, message, chain=()):
    raise ValueError(f"{path}: {message}" + (" [chain " + " -> ".join(chain) + "]" if chain else ""))


def _contained(root, relative):
    if (not isinstance(relative, str) or not relative or "\\" in relative
            or ":" in relative or Path(relative).is_absolute()
            or ".." in relative.split("/")):
        _fail(root, "path escape or invalid relative path: " + str(relative))
    path = (root / relative).resolve()
    if not path.is_relative_to(root):
        _fail(root, "path escape: " + relative)
    return path


def _ids(data, key, path) -> tuple[str, ...]:
    value = data.get(key, [])
    if not is_identifier_list(value):
        _fail(path, "invalid identifier list: " + key)
    return tuple(sorted(value, key=str.lower))


def _text(data, key, path, default=None):
    value = data.get(key, default)
    if not isinstance(value, str) or not value:
        _fail(path, "invalid string: " + key)
    return value


@dataclass(frozen=True)
class _PluginInfo:
    name: str
    path: Path
    dependencies: tuple[str, ...]
    platforms: tuple[str, ...]


@dataclass
class _ModuleInfo:
    name: str
    project: str
    path: Path
    logical: str
    plugin: str = ""
    host: _Host = "Runtime"
    phase: _Phase = "Providers"
    platforms: tuple[str, ...] = ()
    # Unloaded plugin modules have no outgoing edges during reachability checks.
    descriptor: ModuleDescriptor | None = None
    dependencies: ModuleDependencies = field(default_factory=ModuleDependencies)


class _PluginDiscovery:
    """Descriptors and watched inputs for one target. Plugin modules load only when eligible."""

    def __init__(self, platform, build_catalog, descriptor_context):
        self.platform = platform
        self.build_catalog = build_catalog
        self.descriptor_context = descriptor_context if descriptor_context is not None else DescriptorContext()
        self.inputs: dict[str, str] = {}
        self.locations: dict[str, Path] = {}
        self.discovery_directories: set[Path] = set()
        self.projects = {}
        self.project_dependencies = {}
        self.plugins: dict[str, _PluginInfo] = {}
        self.modules: dict[str, _ModuleInfo] = {}

    def read_document(self, path):
        try:
            document = self.descriptor_context.read(path)
            data = document.data
            if not isinstance(data, dict):
                _fail(path, "descriptor must be an object")
        except DuplicateJsonKeyError as error:
            _fail(path, "duplicate JSON field " + error.key)
        except (OSError, UnicodeError, json.JSONDecodeError) as error:
            _fail(path, str(error))
        return document

    def track(self, logical, path, document):
        self.locations[logical] = path
        self.inputs[logical] = document.fingerprint

    def load_dependencies(self, mod: _ModuleInfo) -> None:
        path = mod.path
        document = self.read_document(path)
        self.track(mod.logical, path, document)
        if document.data.get("ModuleName") != mod.name:
            _fail(path, "ModuleName mismatch: " + mod.name)
        descriptor = self.descriptor_context.load_module(path, mod.project)
        mod.descriptor = descriptor
        mod.dependencies = descriptor.dependencies_for(self.platform)

    def add_module(self, mod: _ModuleInfo) -> None:
        if not is_identifier(mod.name):
            _fail(mod.path, "invalid module " + mod.name)
        key = mod.name.lower()
        if key in self.modules:
            _fail(mod.path, f"duplicate module {mod.name} also in {self.modules[key].path}")
        self.modules[key] = mod
        if not mod.plugin:
            self.load_dependencies(mod)

    def load_projects(self, engine_root, project_file, project_files):
        files = {Path(p).resolve() for p in project_files} | {engine_root / "Engine.dproject", project_file}
        for path in sorted(files, key=lambda p: p.as_posix()):
            document = self.read_document(path)
            if "Plugins" in document.data:
                _fail(path, "Move plugin startup choices to Configs/Plugins.json; use PluginDependencies for required plugins")
            project = self.descriptor_context.load_project(path)
            name = project.name
            if not is_identifier(name) or name.lower() in self.project_dependencies:
                _fail(path, "invalid or duplicate project " + name)
            logical = "Project/" + name
            # Project edits trigger configuration but do not identify native plugin artifacts.
            self.locations[logical] = path
            if not self.build_catalog:
                self.inputs[logical] = document.fingerprint
            self.project_dependencies[name.lower()] = {dep.lower() for dep in project.plugin_dependencies}
            self.projects[path] = project
            for module, relative in sorted(project.module_dirs.items()):
                self.add_module(_ModuleInfo(
                    name=module, project=name, logical=logical + "/" + module,
                    path=_contained(project.project_dir, relative) / (module + ".dmodule"),
                ))

    def load_plugin(self, path, project):
        directory = path.parent
        if path.resolve().parent != directory.resolve():
            _fail(path, "path escape")
        document = self.read_document(path)
        data = document.data
        allowed = {"$schema", "SchemaVersion", "Id", "DisplayName", "Version", "Dependencies",
                   "Platforms", "Content", "Shaders", "Configs", "Modules"}
        if set(data) - allowed or type(data.get("SchemaVersion")) is not int or data["SchemaVersion"] != 1:
            _fail(path, "unknown schema version or field")
        name = _text(data, "Id", path)
        if not is_identifier(name) or name.lower() in self.plugins:
            _fail(path, "invalid or duplicate plugin " + name)
        logical = "Plugin/" + name
        self.track(logical, path, document)
        for field in ("$schema", "DisplayName", "Version"):
            if field in data:
                _text(data, field, path)
        for field in ("Content", "Shaders", "Configs"):
            if field in data:
                _contained(directory.resolve(), data[field])
        self.plugins[name.lower()] = _PluginInfo(
            name=name, path=path, dependencies=_ids(data, "Dependencies", path),
            platforms=_ids(data, "Platforms", path),
        )
        entries_modules = data.get("Modules", [])
        if not isinstance(entries_modules, list):
            _fail(path, "Modules must be an array")
        for module in entries_modules:
            if not isinstance(module, dict) or set(module) - {"Name", "Path", "Host", "Phase", "Platforms"}:
                _fail(path, "invalid module fields")
            mod_name = _text(module, "Name", path)
            host, phase = module.get("Host", "Runtime"), module.get("Phase", "Providers")
            if host not in ("Runtime", "Editor") or phase not in PHASES or (host == "Runtime" and phase == "EditorReady"):
                _fail(path, "invalid host/phase")
            mod_path = _contained(directory.resolve(), _text(module, "Path", path))
            self.add_module(_ModuleInfo(
                name=mod_name, project=project, logical=logical + "/" + mod_name,
                path=mod_path / (mod_name + ".dmodule"), plugin=name, host=host, phase=phase,
                platforms=_ids(module, "Platforms", path),
            ))

    def discover(self, directory, search_root, target_project):
        if self.build_catalog:
            self.discovery_directories.add(directory)
        if not directory.exists():
            return
        if directory.is_symlink() or directory.absolute() != directory.resolve():
            _fail(directory, "symbolic plugin directories are unsupported")
        if not directory.resolve().is_relative_to(search_root.resolve()):
            _fail(directory, "path escape")
        entries = sorted(directory.iterdir(), key=lambda p: p.name)
        descriptors = [p for p in entries if p.suffix == ".dplugin" and p.is_file()]
        if len(descriptors) > 1:
            _fail(directory, "multiple plugin descriptors")
        if descriptors:
            self.load_plugin(descriptors[0], target_project)
            return
        for entry in entries:
            if entry.is_dir():
                self.discover(entry, search_root, target_project)

    def load_plugins(self, engine_root: Path, project: ProjectDescriptor):
        builtin_manifest = engine_root / "BuiltinPlugins.json"
        if builtin_manifest.exists():
            manifest = self.read_document(builtin_manifest).data
            descriptors = manifest.get("Descriptors")
            if (set(manifest) != {"Descriptors"} or not isinstance(descriptors, list)
                    or any(not isinstance(path, str) for path in descriptors)):
                _fail(builtin_manifest, "expected a Descriptors array of plugin paths")
            root = engine_root / "Plugins"
            engine = self.descriptor_context.load_project(engine_root / "Engine.dproject")
            for relative in descriptors:
                path = root / relative
                resolved = _contained(root, relative)
                if path.suffix != ".dplugin" or path.absolute() != resolved:
                    _fail(builtin_manifest, "invalid or symbolic plugin descriptor: " + relative)
                self.load_plugin(path, engine.name)
        if project.project_dir != engine_root:
            root = project.project_dir / "Plugins"
            self.discover(root, root, project.name)

    def plugin_descriptors(self) -> tuple[Path, ...]:
        # Include content-only plugins and declarations outside the active variant.
        return tuple(plugin.path for plugin in self.plugins.values()) + tuple(
            module.path for module in self.modules.values() if module.plugin
        )

    def initial_choices(self, project_file, target_project):
        if self.build_catalog:
            return {key: True for key, plugin in self.plugins.items()
                    if not plugin.platforms or self.platform in plugin.platforms}

        startup = project_file.parent / "Configs/Plugins.json"
        logical = "Startup/" + target_project
        if not startup.exists():
            self.inputs[logical] = fingerprint(b"")
            self.locations[logical] = startup
            return {}
        document = self.read_document(startup)
        self.track(logical, startup, document)
        if set(document.data) - {"Plugins"}:
            _fail(startup, "unknown startup configuration field")
        overrides = plugin_overrides(document.data.get("Plugins", {}), startup)
        return {name.lower(): enabled for name, enabled in overrides.items()}


@dataclass
class _PluginSelection:
    selected: dict[str, str]  # Normalized key to declared spelling, dependencies first.
    reasons: dict[str, set[str]]
    inactive: dict[str, str]


def _select_plugins(discovery: _PluginDiscovery, project_file: Path) -> _PluginSelection:
    plugins = discovery.plugins
    target_project = discovery.projects[project_file].name
    required = discovery.project_dependencies[target_project.lower()]
    explicit = discovery.initial_choices(project_file, target_project)
    seen_required = set()

    def require(key):
        if key in seen_required:
            return
        seen_required.add(key)
        if key not in plugins:
            _fail(project_file, "missing plugin descriptor " + key, [key])
        if explicit.get(key) is False:
            _fail(project_file, "Cannot disable project-required plugin " + plugins[key].name)
        explicit[key] = True
        for dependency in plugins[key].dependencies:
            require(dependency.lower())

    for key in sorted(required):
        require(key)
    for name in explicit:
        if name not in plugins:
            _fail(project_file, "missing plugin descriptor " + name, [name])

    selected, visiting, reasons = {}, [], {}

    def visit(key, chain):
        if key not in plugins:
            _fail(project_file, "missing plugin descriptor " + key, chain)
        plugin = plugins[key]
        if plugin.platforms and discovery.platform not in plugin.platforms:
            _fail(plugin.path, "ineligible plugin platform", chain)
        if key in visiting:
            _fail(plugin.path, "plugin dependency cycle", chain)
        if key in selected:
            return
        visiting.append(key)
        for dep in plugin.dependencies:
            reasons.setdefault(dep.lower(), set()).add("RequiredBy:" + plugin.name)
            visit(dep.lower(), chain + [dep])
        visiting.pop()
        selected[key] = plugin.name

    inactive = {}

    def disabled_dependency(key, seen):
        if explicit.get(key) is False:
            return plugins[key].name
        if key not in plugins or key in seen:
            return None
        seen.add(key)
        for dependency in plugins[key].dependencies:
            disabled = disabled_dependency(dependency.lower(), seen)
            if disabled:
                return disabled
        return None

    has_disabled = False in explicit.values()
    for key in sorted(k for k, enabled in explicit.items() if enabled):
        disabled = disabled_dependency(key, set()) if has_disabled else None
        if disabled:
            inactive[plugins[key].name] = "Requires disabled plugin " + disabled
            continue
        reasons.setdefault(key, set()).add("Explicit")
        visit(key, [plugins[key].name])
    return _PluginSelection(selected, reasons, inactive)


def _required_edges(mod: _ModuleInfo):
    dependencies = mod.dependencies
    return (name.lower() for name in dependencies.dynamic + dependencies.required)


def _module_reachability(discovery: _PluginDiscovery, engine_root, project_file, runtime_variant, active):
    modules = discovery.modules

    def project_roots(variant):
        roots = set()
        for path, project in discovery.projects.items():
            if path not in (project_file, engine_root / "Engine.dproject"):
                continue
            try:
                roots.update(name.lower() for name in project.get_enabled_root_modules(variant))
            except ValueError as error:
                _fail(path, str(error))
        return sorted(roots)

    def extend_reachable(roots, reached):
        pending = list(roots)
        while pending:
            key = pending.pop()
            if key in reached or key not in modules:
                continue
            reached.add(key)
            pending.extend(_required_edges(modules[key]))

    roots_by_variant = {variant: project_roots(variant) for variant in _VARIANTS}
    reachable = {variant: set() for variant in _VARIANTS}
    for variant in _VARIANTS:
        extend_reachable(roots_by_variant[variant], reachable[variant])
    # Classify ordinary roots before expanding the current variant with active plugins.
    editor_only = reachable["DurinEditor"] - reachable["DurinGame"]
    enabled_modules = reachable[runtime_variant]
    extend_reachable(active, enabled_modules)

    return roots_by_variant[runtime_variant], enabled_modules, editor_only


def _validate_modules(discovery: _PluginDiscovery, selected, engine_root, project_file, runtime_variant):
    modules = discovery.modules
    plugins = discovery.plugins

    def eligible(mod: _ModuleInfo) -> bool:
        return (
            (not mod.plugin or mod.plugin.lower() in selected)
            and (not mod.platforms or discovery.platform in mod.platforms)
            and (runtime_variant == "DurinEditor" or mod.host != "Editor")
        )

    active = set()
    for key, mod in modules.items():
        if mod.plugin and eligible(mod):
            owner_root = plugins[mod.plugin.lower()].path.parent
            mod.path = _contained(owner_root, mod.path.relative_to(owner_root).as_posix())
            discovery.load_dependencies(mod)
            active.add(key)

    roots, enabled_modules, editor_only = _module_reachability(
        discovery, engine_root, project_file, runtime_variant, active
    )

    def edges(mod: _ModuleInfo, root_host: _Host):
        yield from _required_edges(mod)
        # Runtime plugins can use ordinary modules with optional editor implementations.
        # Plugin-owned optional edges still obey the host contract.
        conditional_runtime = root_host == "Runtime" and not mod.plugin
        for name in mod.dependencies.optional:
            dep = name.lower()
            if dep not in enabled_modules or not eligible(modules[dep]):
                continue
            if conditional_runtime and not modules[dep].plugin and dep in editor_only:
                continue
            yield dep

    def check_edge(mod: _ModuleInfo, target: _ModuleInfo, root_host: _Host, root_phase: _Phase, next_chain):
        if target.plugin and not mod.plugin and eligible(target):
            declarations = discovery.project_dependencies[mod.project.lower()]
            if target.plugin.lower() not in declarations:
                _fail(mod.path, "undeclared project plugin dependency: " + target.plugin, next_chain)
        editor_target = target.host == "Editor" or (not target.plugin and target.name.lower() in editor_only)
        if root_host == "Runtime" and editor_target:
            _fail(mod.path, "Runtime-to-Editor dependency", next_chain)
        if target.plugin and mod.plugin and mod.plugin.lower() != target.plugin.lower():
            declared = discovery.plugins[mod.plugin.lower()].dependencies
            if target.plugin.lower() not in {v.lower() for v in declared}:
                _fail(mod.path, "undeclared plugin dependency", next_chain)
        if target.plugin and PHASES.index(root_phase) < PHASES.index(target.phase):
            _fail(mod.path, "invalid phase edge", next_chain)

    module_order, done = [], set()

    def walk_root(root_key: str, root_host: _Host):
        root = modules[root_key]
        # The same module can be reached under different host and phase constraints.
        walk_seen = set()

        def walk_module(key, chain, stack):
            if key not in modules:
                _fail(root.path, "missing module " + key, chain)
            mod = modules[key]
            if not eligible(mod):
                _fail(mod.path, "disabled or ineligible module", chain)
            if key in stack:
                _fail(mod.path, "module dependency cycle", chain)
            if key in walk_seen:
                return
            walk_seen.add(key)
            stack = stack + [key]
            dynamic = {name.lower() for name in mod.dependencies.dynamic}
            for dep in sorted(edges(mod, root_host)):
                target = modules.get(dep)
                next_chain = chain + [target.name if target else dep]
                if target:
                    check_edge(mod, target, root_host, root.phase, next_chain)
                walk_module(dep, next_chain, [] if dep in dynamic else stack)
            if key in active and key not in done:
                assert mod.descriptor is not None, f"Active module {mod.name} was not loaded"
                done.add(key)
                module_order.append(PluginBuildModule(mod.descriptor, mod.plugin, mod.host, mod.phase))

        walk_module(root_key, [root.name], [])

    for key in sorted(active, key=lambda k: (PHASES.index(modules[k].phase), k)):
        walk_root(key, modules[key].host)
    # Existing project roots may not implicitly activate disabled plugin modules.
    if any(mod.plugin for mod in modules.values()):
        project_host: _Host = "Editor" if runtime_variant == "DurinEditor" else "Runtime"
        for key in roots:
            walk_root(key, project_host)
    return module_order


def _startup_manifest(result: PluginBuildResult, selection: _PluginSelection, platform, runtime_variant):
    manifest = dict(SchemaVersion=1, Platform=platform, RuntimeVariant=runtime_variant,
                    Plugins=[dict(Id=name, Reasons=sorted(selection.reasons[key]))
                             for key, name in selection.selected.items()],
                    **result.to_catalog())
    if selection.inactive:
        manifest["InactivePlugins"] = [dict(Id=key, Reason=reason) for key, reason in sorted(selection.inactive.items())]
    manifest["Fingerprint"] = fingerprint(canonical(manifest).encode("utf-8"))
    return manifest
