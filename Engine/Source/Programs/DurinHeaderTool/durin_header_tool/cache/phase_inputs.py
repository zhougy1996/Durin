"""Shared inputs for the Export and Reflection caches."""

from durin_header_tool import config as configs, io as utils
from durin_header_tool.cache.phase_state import ExportPhaseState, ReflectionPhaseState


def same_cache_context(
    previous: ExportPhaseState | ReflectionPhaseState | None,
    current: ExportPhaseState | ReflectionPhaseState,
) -> bool:
    return (
        previous is not None
        and type(previous) is type(current)
        and previous.schema_version == current.schema_version
        and previous.tool_fingerprint == current.tool_fingerprint
        and previous.module == current.module
        and previous.runtime_variant == current.runtime_variant
        and previous.platform == current.platform
        and previous.context_digest == current.context_digest
    )


def collect_dependency_digests(module_name: str, *, include_self: bool) -> dict[str, str]:
    digests = {}
    for dependency in configs.collect_all_dependent_module_with_export_file(module_name):
        if not include_self and dependency == module_name:
            continue
        path = utils.get_module_export_file_path(dependency)
        if not path.exists():
            raise FileNotFoundError(
                f"Export file for dependent module '{dependency}' not found at expected path: {path}"
            )
        digests[dependency] = utils.calc_sha256(path)
    return digests


def collect_header_fingerprints(
    module_name: str,
    previous: ExportPhaseState | ReflectionPhaseState | None,
) -> dict[str, utils.FileFingerprint]:
    module = configs.get_module_config(module_name)
    fingerprints = {}
    for header in module.reflect_headers:
        path = (module.module_dir / header).resolve()
        if not path.exists():
            raise FileNotFoundError(
                f"Reflect header file '{header}' for module '{module_name}' not found at expected path: {path}"
            )
        old = previous.reflect_headers.get(header) if previous is not None else None
        fingerprints[header] = utils.get_file_fingerprint_with_old_cache(path, old)
    return fingerprints
