"""Forward host configuration to native Game product selection."""

from .build.selection import preset_build_directory, preset_cache_string


def backend_path(host):
    return preset_build_directory(host.preset, root=host.repository.root) / "ExportBackend.json"


def game_configuration(host, requested):
    return requested or preset_cache_string(host.preset, "CMAKE_BUILD_TYPE")
