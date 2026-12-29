from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Mapping

from ..context import RepositoryContext
from .config_io import load_configure_presets, load_local_config, load_profiles
from .errors import BuildToolError
from .models import BuildProfile, ConfigurePreset, LocalConfig
from .request_validation import normalize_run_request, validate_request
from .requests import BuildRequest, ConcreteRequest, NativeTestRequest, RebuildRequest, request_target
from .selection import host_name, select_preset, select_profile
from .settings import BuildPaths


@dataclass
class BuildContext:
    request: ConcreteRequest
    config: LocalConfig
    profile: BuildProfile
    presets: Mapping[str, ConfigurePreset]
    preset: ConfigurePreset
    current_host: str
    cmake: str = ""
    jobs: int = 0
    environment: dict[str, str] | None = None
    repository: RepositoryContext | None = None
    managed_ninja: Path | None = None
    shared_jobs: bool = False

    @property
    def job_description(self) -> str:
        if not self.jobs:
            return ""
        return f"{self.jobs} shared" if self.shared_jobs else str(self.jobs)

    @property
    def target(self) -> str:
        if isinstance(self.request, (BuildRequest, RebuildRequest)):
            return request_target(self.request) or "all"
        if isinstance(self.request, NativeTestRequest):
            target = request_target(self.request)
            return "all" if target.casefold() == "all" else target
        return ""


def create_build_context(
    request: ConcreteRequest,
    *,
    repository: RepositoryContext,
) -> BuildContext:
    paths = BuildPaths.from_repository(repository)
    config = load_local_config(paths.local_config_file)
    if request.environment_setup:
        config = config.with_environment_script(request.environment_setup)
    profiles = load_profiles(paths.profile_file)
    current_host = host_name()
    profile = select_profile(
        profiles,
        requested=request.profile,
        configured=config.default_build_profile,
        current_host=current_host,
        profile_file=paths.profile_file,
    )
    presets = load_configure_presets(paths.preset_file)
    preset = select_preset(profile, presets, requested=request.preset, preset_file=paths.preset_file)
    request = normalize_run_request(
        request,
        preset=preset,
        root=repository.root,
        default_project=repository.config.paths.default_game_project,
    )
    validate_request(request, preset)
    return BuildContext(request, config, profile, presets, preset, current_host, repository=repository)


def derive_build_context(base: BuildContext, request: ConcreteRequest) -> BuildContext:
    if base.repository is None:
        raise BuildToolError("Derived build contexts require an explicit repository context.")
    paths = BuildPaths.from_repository(base.repository)
    preset = select_preset(base.profile, base.presets, requested=request.preset, preset_file=paths.preset_file)
    request = normalize_run_request(
        request,
        preset=preset,
        root=paths.root,
        default_project=base.repository.config.paths.default_game_project,
    )
    validate_request(request, preset)
    return BuildContext(
        request=request,
        config=base.config,
        profile=base.profile,
        presets=base.presets,
        preset=preset,
        current_host=base.current_host,
        cmake=base.cmake,
        jobs=base.jobs if request.jobs is None else request.jobs,
        environment=base.environment,
        managed_ninja=base.managed_ninja,
        shared_jobs=base.shared_jobs and request.jobs is None,
        repository=base.repository,
    )
