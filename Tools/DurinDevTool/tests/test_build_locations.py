from . import build_request_fixtures as request_fixtures

import io
from functools import partial
from pathlib import Path
from unittest import mock

import pytest


REPO_ROOT = Path(__file__).resolve().parents[3]
from durin_dev_tool.build import build_context, errors, models, requests, settings
from durin_dev_tool.build import locations as build_locations
from durin_dev_tool.build import operations as build_operations
from durin_dev_tool.build import opener as build_opener
from durin_dev_tool.build import runtime as build_runtime
from durin_dev_tool.build.output import BuildOutput


make_profile = partial(request_fixtures.make_profile, ("debug",))
make_preset = partial(request_fixtures.make_preset, testing=None)


@pytest.fixture
def location_root(tmp_path):
    path = tmp_path / "location root"
    path.mkdir()
    return path


class TestBuildLocations:
    def test_registry_resolves_canonical_locations_in_stable_order(
        self,
        location_root,
    ) -> None:
        root = location_root
        profile = make_profile()
        preset = make_preset()

        locations = build_locations.resolve_all_locations(
            profile=profile,
            preset=preset,
            root=root,
        )

        assert tuple(location.spec.name for location in locations) == (
            "root",
            "build",
            "binaries",
            "output",
            "runtime",
            "saved",
            "configs",
            "runtime-logs",
            "tests",
            "logs",
        )
        assert tuple(location.path for location in locations) == (
            root,
            root / "Build/debug",
            root / "Engine/Binaries",
            root / "Engine/Binaries/Win64/Debug",
            root / "Engine/Binaries/Win64/Debug/Runtime/DurinEditor",
            root / "Engine/Binaries/Win64/Debug/Runtime/DurinEditor/Saved",
            root / "Engine/Binaries/Win64/Debug/Runtime/DurinEditor/Saved/Configs",
            root / "Engine/Binaries/Win64/Debug/Runtime/DurinEditor/Saved/Logs",
            root / "Engine/Binaries/Win64/Debug/Tests/DurinEditor/Bin",
            root / "Build/.agent-state/logs",
        )
        assert locations[0].is_directory
        assert not any(location.is_directory for location in locations[1:])

    def test_location_names_and_aliases_are_case_insensitive(self) -> None:
        canonical = build_locations.resolve_location("binaries", root=REPO_ROOT)
        alias = build_locations.resolve_location("BIN", root=REPO_ROOT)
        assert alias.spec is canonical.spec
        assert alias.path == canonical.path
        assert build_locations.location_names() == (
            "root",
            "build",
            "binaries",
            "output",
            "runtime",
            "saved",
            "configs",
            "runtime-logs",
            "tests",
            "logs",
        )
        assert build_locations.resolve_location(
            "engine-logs",
            profile=make_profile(),
            preset=make_preset(),
            root=Path("repo"),
        ).path == Path("repo/Engine/Binaries/Win64/Debug/Runtime/DurinEditor/Saved/Logs")

    def test_unknown_location_lists_bounded_choices(self) -> None:
        with pytest.raises(errors.BuildToolError, match="Available locations: root, build"):
            build_locations.resolve_location("unknown")

    def test_context_locations_require_profile_and_preset(self) -> None:
        with pytest.raises(errors.BuildToolError, match="selected CMake preset"):
            build_locations.resolve_location("build")
        with pytest.raises(errors.BuildToolError, match="selected build profile"):
            build_locations.resolve_location("output", preset=make_preset())

    def test_runtime_executable_path_uses_shared_location(self) -> None:
        profile = make_profile()
        preset = make_preset()
        root = Path("repo")
        assert build_runtime.runtime_executable_path(profile, preset, root=root) == (
            root
            / "Engine/Binaries/Win64/Debug/Runtime/DurinEditor/DurinEditor.exe"
        )

    def test_windows_opener_uses_startfile_for_existing_directory(
        self,
        location_root,
    ) -> None:
        root = location_root
        location = build_locations.resolve_location("root", root=root)
        with mock.patch.object(
            build_opener.os,
            "startfile",
            create=True,
        ) as startfile:
            build_opener.open_location(location, current_host="windows")
        startfile.assert_called_once_with(root)

    @pytest.mark.parametrize(
        ("current_host", "command"),
        (("macos", "open"), ("linux", "xdg-open")),
    )
    def test_posix_opener_uses_host_file_manager(
        self,
        location_root,
        current_host: str,
        command: str,
    ) -> None:
        root = location_root
        location = build_locations.resolve_location("root", root=root)
        with mock.patch.object(build_opener.subprocess, "Popen") as popen:
            build_opener.open_location(location, current_host=current_host)
        assert popen.call_args.args[0][0] == command
        assert str(root) in popen.call_args.args[0]

    def test_opener_rejects_missing_directory_before_platform_dispatch(self) -> None:
        profile = make_profile()
        preset = make_preset()
        location = build_locations.resolve_location(
            "runtime",
            profile=profile,
            preset=preset,
            root=Path("missing-root"),
        )
        with mock.patch.object(
            build_opener.os,
            "startfile",
            create=True,
        ) as startfile, pytest.raises(
            errors.BuildToolError,
            match="Runtime directory was not found",
        ) as raised:
            build_opener.open_location(location, current_host="windows")
        startfile.assert_not_called()
        assert raised.value.recovery == (
            "Build the complete runtime first with build all."
        )

    @pytest.mark.parametrize("action, location", [
        (models.Action.PATH, "runtime"), (models.Action.OPEN, "bin"), (models.Action.PATH, None),
    ])
    def test_location_command(self, action, location):
        preset = make_preset()
        request = requests.LocationRequest(
            action=action, location=location, all_locations=location is None,
            output=requests.OutputOptions(color="never"),
        )
        context = build_context.BuildContext(
            request, models.LocalConfig(), make_profile(), {preset.name: preset}, preset, "windows",
        )
        stdout = io.StringIO()
        output = BuildOutput(color="never", stdout=stdout, stderr=io.StringIO())
        root = settings.default_build_paths().root
        with mock.patch.object(build_operations, "open_location") as opened:
            build_operations.execute_location_request(request, context, output)
        if location == "bin":
            assert opened.call_args.args[0].path == root / "Engine/Binaries"
            assert str(root / "Engine/Binaries") in stdout.getvalue()
        elif location == "runtime":
            assert stdout.getvalue().strip() == str(root / "Engine/Binaries/Win64/Debug/Runtime/DurinEditor")
        else:
            entries = dict(line.split("\t", 1) for line in stdout.getvalue().splitlines())
            assert entries["root"] == str(root)
            assert entries["binaries"] == str(root / "Engine/Binaries")
