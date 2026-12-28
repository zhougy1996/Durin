"""Adapt DurinBuild plugin metadata to DevTool errors and descriptors."""
from durin_build import plugin_config

from ..errors import DevToolError


def resolve_plugins(engine_root, project_file, **kwargs):
    try:
        return plugin_config.resolve_plugins(engine_root, project_file, **kwargs)
    except (ValueError, OSError) as error:
        raise DevToolError(str(error)) from error
