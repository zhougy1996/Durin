from __future__ import annotations

from dataclasses import dataclass, replace
from pathlib import Path
from typing import TypeAlias

from .errors import BuildToolError
from .models import Action, OutputMode

@dataclass(frozen=True)
class RequestContext:
    profile: str = ""
    preset: str = ""
    cmake: str = ""
    environment_setup: str = ""
    jobs: int | None = None


@dataclass(frozen=True)
class OutputOptions:
    color: str = "auto"
    mode: OutputMode = OutputMode.AUTO


@dataclass(frozen=True)
class BaseRequest:
    context: RequestContext = RequestContext()
    output: OutputOptions = OutputOptions()

    @property
    def profile(self) -> str:
        return self.context.profile

    @property
    def preset(self) -> str:
        return self.context.preset

    @property
    def cmake(self) -> str:
        return self.context.cmake

    @property
    def environment_setup(self) -> str:
        return self.context.environment_setup

    @property
    def jobs(self) -> int | None:
        return self.context.jobs

    @property
    def color(self) -> str:
        return self.output.color

    @property
    def output_mode(self) -> OutputMode:
        return self.output.mode

    def with_preset(self, preset: str) -> "BaseRequest":
        return replace(self, context=replace(self.context, preset=preset))

    @property
    def requires_toolchain(self) -> bool:
        return False


@dataclass(frozen=True)
class SimpleRequest(BaseRequest):
    action: Action = Action.SHELL

    @property
    def requires_toolchain(self) -> bool:
        return self.action in {Action.CLEAN, Action.RECOVER}


@dataclass(frozen=True)
class ConfigureRequest(BaseRequest):
    fresh: bool = False
    defines: tuple[str, ...] = ()
    action: Action = Action.CONFIGURE

    @property
    def requires_toolchain(self) -> bool:
        return True


@dataclass(frozen=True)
class BuildRequest(BaseRequest):
    target: str = "all"
    additional_targets: tuple[str, ...] = ()
    action: Action = Action.BUILD

    @property
    def requires_toolchain(self) -> bool:
        return True


@dataclass(frozen=True)
class RebuildRequest(BaseRequest):
    target: str = "all"
    additional_targets: tuple[str, ...] = ()
    action: Action = Action.REBUILD

    @property
    def requires_toolchain(self) -> bool:
        return True


@dataclass(frozen=True)
class NativeTestRequest(BaseRequest):
    target: str = ""
    test_filter: str = ""
    test_operation: str = "run"
    test_query: str = ""
    test_isolate: bool = False
    test_report_path: Path | None = None
    test_timeout_seconds: int = 300
    action: Action = Action.TEST
    test_parallel_jobs: int | None = None
    test_report_enabled: bool = False
    additional_targets: tuple[str, ...] = ()

    @property
    def requires_toolchain(self) -> bool:
        return self.test_operation == "run"


@dataclass(frozen=True)
class RunRequest(BaseRequest):
    project_path: Path | None = None
    run_arguments: tuple[str, ...] = ()
    action: Action = Action.RUN

    def with_project_path(self, project_path: Path) -> "RunRequest":
        return replace(self, project_path=project_path)


@dataclass(frozen=True)
class PurgeRequest(BaseRequest):
    all_presets: bool = False
    yes: bool = False
    action: Action = Action.PURGE


@dataclass(frozen=True)
class LocationRequest(BaseRequest):
    action: Action = Action.PATH
    location: str = ""
    all_locations: bool = False

    def __post_init__(self) -> None:
        if self.action is Action.PATH:
            if bool(self.location) == self.all_locations:
                raise BuildToolError("path requires either one location or --all.")
        elif self.action is Action.OPEN:
            if not self.location:
                raise BuildToolError("open requires one location.")
        else:
            raise BuildToolError("location requests require path or open action.")


ConcreteRequest: TypeAlias = (
    SimpleRequest
    | ConfigureRequest
    | BuildRequest
    | RebuildRequest
    | NativeTestRequest
    | RunRequest
    | PurgeRequest
    | LocationRequest
)


AnyRequest: TypeAlias = ConcreteRequest


def request_target(request: AnyRequest) -> str:
    if isinstance(request, (BuildRequest, RebuildRequest, NativeTestRequest)):
        return " ".join((request.target, *request.additional_targets))
    return ""
