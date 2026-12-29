import io
import json
from unittest import mock

import pytest

from durin_dev_tool.build import build_context, errors, models
from durin_dev_tool.build import core as build_core
from durin_dev_tool.build import recovery as build_recovery
from durin_dev_tool.build.output import BuildOutput
from durin_dev_tool.build.requests import SimpleRequest

from .build_request_fixtures import make_preset, make_profile


def execute(marker, action, target, operation):
    build_recovery.execute_with_recovery_marker(
        action=action, marker_file=marker,
        metadata={"pid": 2, "action": action.value, "target": target}, operation=operation,
    )


def unexpected_build(_target):
    pytest.fail("blocked recovery started a build")


@pytest.mark.parametrize("shared", [False, True])
def test_interruption_marker_requires_rebuild(tmp_path, shared):
    marker = tmp_path / "interrupted.json"
    marker.write_text(json.dumps({"action": "build", "target": "Core", "sharedJobs": shared}))
    with pytest.raises(errors.BuildToolError, match="did not return normally") as blocked:
        execute(marker, models.Action.BUILD, "Core", unexpected_build)
    assert "run recover" in blocked.value.recovery
    assert (build_recovery.SLOT_HINT in blocked.value.recovery) == shared
    execute(marker, models.Action.REBUILD, "Core", lambda _: None)
    assert not marker.exists()


@pytest.mark.parametrize("action, recorded, requested", [
    ("build", "Core", "Editor"),
    ("test", "DurinNativeTests", "all"),
])
def test_rebuild_must_cover_interrupted_target(tmp_path, action, recorded, requested):
    marker = tmp_path / "interrupted.json"
    original = json.dumps({"action": action, "target": recorded})
    marker.write_text(original)
    with pytest.raises(errors.BuildToolError, match=recorded) as blocked:
        execute(marker, models.Action.REBUILD, requested, unexpected_build)
    assert recorded in blocked.value.recovery
    assert marker.read_text() == original


@pytest.mark.parametrize("action, target", [("build", "Core"), ("test", "WorldTests;ViewportTests")])
def test_recover_builds_recorded_targets_together_and_clears_marker(tmp_path, action, target):
    marker = tmp_path / "interrupted.json"
    marker.write_text(json.dumps({"action": action, "target": target}))
    builds = []
    execute(marker, models.Action.RECOVER, "recorded-target", builds.append)
    assert builds == [target]
    assert not marker.exists()


@pytest.mark.parametrize("original", ['{"action":"unknown","target":"Core"}', "{invalid"])
def test_invalid_marker_cannot_be_resumed(tmp_path, original):
    marker = tmp_path / "interrupted.json"
    marker.write_text(original)
    assert build_recovery.recovery_target(marker) == "all"
    with pytest.raises(errors.BuildToolError, match="cannot be resumed safely"):
        execute(marker, models.Action.RECOVER, "recorded-target", unexpected_build)
    assert marker.read_text() == original


def test_recover_builds_incrementally_without_cleaning(tmp_path):
    preset = make_preset()
    context = build_context.BuildContext(
        SimpleRequest(action=models.Action.RECOVER), models.LocalConfig(), make_profile(),
        {"debug": preset}, preset, "windows", cmake="cmake", jobs=4, environment={"PATH": "cached"},
    )
    output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
    with (
        mock.patch.object(build_core, "preset_build_directory", return_value=tmp_path),
        mock.patch.object(build_core, "build_tree_state", return_value=build_core.BuildTreeState.CURRENT),
        mock.patch.object(build_core, "ninja_uses_english_msvc_prefix", return_value=True),
        mock.patch.object(build_core, "run_command") as run,
    ):
        build_core.perform_action(context, output, target_override="Core")
    run.assert_called_once()
    command = run.call_args.args[0]
    assert {"--build", str(tmp_path), "--target", "Core"} <= set(command)
    assert not {"clean", "--clean-first", "--fresh"}.intersection(command)
