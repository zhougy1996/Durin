"""Bind selected project plugins to the existing module pipeline."""
from . import environment, project_config, module_config
from durin_build.plugin_config import PluginBuildResult, canonical, enumerate_plugin_build

BUILD_RESULTS: dict[str, PluginBuildResult] = {}


def load_plugin_build_context(descriptors):
    from durin_header_tool import config as configs
    projects = project_config.WORKSPACE.projects
    BUILD_RESULTS.clear()
    engine_root = environment.DURIN_ENGINE_PROJECT_DIR
    if (not (engine_root / "BuiltinPlugins.json").exists()
            and not any(p.plugin_dependencies or
                        (p.project_dir != engine_root and (p.project_dir / "Plugins").exists())
                        for p in projects)):
        return
    # Preserve ordinary descriptor schema diagnostics before graph enumeration.
    for project in projects:
        for name in project.module_dirs:
            module_config._load_module_config_file(project.module_path(name), project.name, descriptors=descriptors)
    files = [p.path for p in projects]
    registered = {}
    for project in projects:
        result = enumerate_plugin_build(
            engine_root, project.path,
            platform=configs.ARCH, runtime_variant=configs.RUNTIME_VARIANT,
            project_files=files, descriptor_context=descriptors)
        BUILD_RESULTS[project.name] = result
        for entry in result.modules:
            descriptor = entry.descriptor
            key = descriptor.name.casefold()
            if key in registered:
                # The same built-in plugin may appear in several project catalogs.
                if registered[key] != entry:
                    raise ValueError(f"Conflicting workspace module {descriptor.name}: {descriptor.path}")
                continue
            if descriptor.link_type != "Shared":
                raise ValueError(f"{descriptor.path}: native plugin modules require Shared linkage")
            registered[key] = entry
            module = module_config.DurinModuleConfig.from_descriptor(descriptor)
            module.owning_plugin = entry.plugin
            module.plugin_host = entry.host
            module_config.MODULE_CONFIGS[module.module_name] = module


def append_plugin_cmake(content, project_name):
    from durin_header_tool import io as utils
    project_root = project_config.get_project_config(project_name).project_dir
    if project_root != environment.DURIN_ENGINE_PROJECT_DIR:
        # Detect creation even when the project has no plugin catalog yet.
        content.append(f'file(GLOB _durin_plugin_entries CONFIGURE_DEPENDS "{project_root.as_posix()}/Plugins")\n')
    result = BUILD_RESULTS.get(project_name)
    if result is None:
        return
    for directory in result.discovery_directories:
        content.append(f'file(GLOB _durin_plugin_entries CONFIGURE_DEPENDS "{directory.as_posix()}/*")\n')
    catalog_path = utils.get_project_intermediate_build_dir(project_name) / "PluginCatalog.json"
    utils.generate_file(catalog_path, canonical(result.to_catalog()))
    for path in result.locations.values():
        content.append(f'set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "{path.as_posix()}")\n')
    for path in result.plugin_descriptors:
        if path.is_relative_to(project_root):
            content.append(f'set_property(GLOBAL APPEND PROPERTY DURIN_PLUGIN_DESCRIPTORS "{path.as_posix()}")\n')
    content.append(f'durin_register_plugin_catalog("{project_name}" "{catalog_path.as_posix()}" '
                   f'{int(result.has_plugins)})\n')
    for entry in result.modules:
        descriptor = entry.descriptor
        paths = ""
        if descriptor.owning_project == project_name:
            metadata = utils.get_module_cmake_file_path(descriptor.name)
            paths = f' "{descriptor.path.parent.as_posix()}" "{metadata.as_posix()}"'
        content.append(f'durin_register_plugin_module("{project_name}" "{descriptor.name}" '
                       f'"{entry.plugin}" "{entry.host}"{paths})\n')
