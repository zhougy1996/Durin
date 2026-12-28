from durin_build.descriptor_context import DescriptorContext
from durin_build.workspace import WorkspaceIndex

from . import environment
from .environment import (
    ARCH,
    CACHE_FINGERPRINT,
    DHT_ROOT_DIR,
    DURIN_ENGINE_PROJECT_DIR,
    DURIN_ROOT_DIR,
    RUNTIME_VARIANT,
    TOOL_FINGERPRINT,
)
from .module_config import (
    DurinModuleConfig,
    collect_all_dependent_module_export_files,
    collect_all_dependent_module_with_export_file,
    collect_all_dependent_modules,
    collect_enabled_modules_for_project,
    get_module_config,
    is_module_enabled_for_active_runtime_variant,
)
from durin_build.runtime_variant_config import DurinRuntimeVariantConfig, get_runtime_variant_config
from .project_config import (
    ProjectDescriptor,
    read_project_descriptor,
    find_module,
    get_project_config,
)


def cache_fingerprint() -> str:
    """Standalone callers can still supply just the tool fingerprint."""
    from durin_header_tool.model.reflection_info import TOOL_VERSION
    return CACHE_FINGERPRINT or TOOL_FINGERPRINT or TOOL_VERSION


def init_configs(project_files=()):
    descriptors = DescriptorContext()
    engine_project_file = environment.DURIN_ENGINE_PROJECT_DIR / "Engine.dproject"
    files = (engine_project_file, *project_files)
    project_config.WORKSPACE = WorkspaceIndex(
        descriptors.load_project(path) for path in dict.fromkeys(path.resolve() for path in files)
    )
    module_config.MODULE_CONFIGS.clear()
    module_config.ENABLED_MODULES.clear()

    from .plugin_build import load_plugin_build_context
    load_plugin_build_context(descriptors)
