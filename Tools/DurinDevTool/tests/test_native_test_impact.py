from pathlib import Path
from dataclasses import replace

import pytest

from durin_dev_tool.build.native_test_impact import (
    analyze_affected_tests,
    discover_changed_paths,
)
from durin_dev_tool.build.native_test_registry import NativeTestProject, NativeTestRegistry, NativeTestTarget


def target(
    name: str,
    *,
    kind: str = "feature",
    domains: tuple[str, ...] = (),
    modules: tuple[str, ...] = (),
    sources: tuple[str, ...] = (),
    project: str = "Engine",
) -> NativeTestTarget:
    return NativeTestTarget(
        name=name,
        kind=kind,
        domains=domains,
        modules=modules,
        backends=(),
        stacks=(),
        execution_host="direct",
        resolved_execution_host="direct",
        resource_locks=(),
        heavy_runtime=False,
        private_source_owner="",
        private_source_rationale="",
        sources=sources,
        project=project,
    )


def registry(tmp_path: Path) -> NativeTestRegistry:
    return NativeTestRegistry(
        tmp_path / "registry.json",
        "debug",
        (
            target("CoreTests", kind="contract", domains=("core",), modules=("core",),
                   sources=("Engine/Tests/Native/Misc/Private/CoreTests.cpp",)),
            target(
                "RenderContractTests",
                kind="contract",
                domains=("renderer",),
                modules=("rendercore",),
            ),
            target(
                "RendererIntegrationTests",
                kind="integration",
                domains=("renderer",),
                modules=("renderer", "rendercore"),
            ),
            target(
                "RendererQualificationTests",
                kind="qualification",
                domains=("renderer",),
                modules=("renderer",),
            ),
        ),
        projects=(NativeTestProject("Engine", "Engine/Engine.dproject", "Engine/Tests/Native"),),
    )


def test_source_module_changes_select_all_ordinary_consumers(tmp_path: Path) -> None:
    affected = analyze_affected_tests(
        registry(tmp_path),
        ("Engine/Source/Runtime/RenderCore/Private/Shader.cpp",),
    )

    assert affected.modules == ("rendercore",)
    assert affected.names == ("RenderContractTests", "RendererIntegrationTests")
    assert not affected.run_all


def test_unknown_test_source_falls_back_to_project_without_domain_guessing(tmp_path: Path) -> None:
    affected = analyze_affected_tests(
        registry(tmp_path),
        ("Engine/Tests/Native/EngineTests/Private/Renderer/SceneTests.cpp",),
    )

    assert affected.projects == ("Engine",)
    assert affected.names == ("CoreTests", "RenderContractTests", "RendererIntegrationTests")


def test_native_test_filename_selects_its_exact_registered_target(tmp_path: Path) -> None:
    affected = analyze_affected_tests(
        registry(tmp_path),
        ("Engine/Tests/Native/Misc/Private/CoreTests.cpp",),
    )

    assert affected.names == ("CoreTests",)
    assert "changed native-test targets: CoreTests" in affected.reasons


def test_documentation_only_change_requires_no_native_tests(tmp_path: Path) -> None:
    affected = analyze_affected_tests(
        registry(tmp_path),
        ("Documentation/Agents/Testing.md", "AGENTS.md"),
    )

    assert not affected.run_all
    assert affected.names == ()


def test_exact_source_ownership_does_not_depend_on_target_or_directory_name(tmp_path):
    source = "Engine/Tests/Native/EngineTests/Private/Editor/PropertyHistory.cpp"
    original = registry(tmp_path)
    configured = replace(original, targets=original.targets + (
        target("EditorPropertyTests", sources=(source,)),
    ))
    result = analyze_affected_tests(configured, (source.replace("/", "\\"),))
    assert result.names == ("EditorPropertyTests",)
    assert not result.projects and not result.run_all


@pytest.mark.parametrize("suffix", [".h", ".cpp", ".cmake"])
def test_unknown_named_file_cannot_narrow_selection_even_with_production_change(tmp_path, suffix):
    result = analyze_affected_tests(registry(tmp_path), (
        "Engine/Tests/Native/Misc/Private/RendererIntegrationTests" + suffix,
        "Engine/Source/Runtime/Core/Private/Name.cpp",
    ))
    assert result.names == ("CoreTests", "RenderContractTests", "RendererIntegrationTests")
    assert result.projects == ("Engine",)


def test_private_source_adds_exact_consumers_without_losing_module_coverage(tmp_path):
    source = "Engine/Source/Runtime/RenderCore/Private/Shader.cpp"
    original = registry(tmp_path)
    configured = replace(original, targets=original.targets + (
        target("PrivateSeamA", sources=(source,)),
        target("PrivateSeamB", sources=(source,)),
    ))
    result = analyze_affected_tests(configured, (source,))
    assert result.names == ("RenderContractTests", "RendererIntegrationTests", "PrivateSeamA", "PrivateSeamB")
    assert result.modules == ("rendercore",)


@pytest.mark.parametrize("kind", ["qualification", "characterization"])
def test_known_opt_in_source_does_not_trigger_ordinary_project_tests(tmp_path, kind):
    source = "Engine/Tests/Native/EngineTests/Private/ExplicitOnly.cpp"
    original = registry(tmp_path)
    configured = replace(original, targets=original.targets + (
        target("ExplicitTests", kind=kind, sources=(source,)),
    ))
    result = analyze_affected_tests(configured, (source,))
    assert not result.names and not result.run_all and not result.projects
    assert "opt-in" in result.reasons[0]


def test_shared_support_source_still_requires_all_even_if_registered(tmp_path):
    source = "Engine/Tests/NativeTestSupport/Private/NativeTestSupport.cpp"
    original = registry(tmp_path)
    configured = replace(original, targets=(target("Consumer", sources=(source,)),))
    assert analyze_affected_tests(configured, (source,)).run_all


def test_shared_test_infrastructure_change_escalates_to_all(tmp_path: Path) -> None:
    affected = analyze_affected_tests(
        registry(tmp_path),
        ("Tools/DurinDevTool/durin_dev_tool/build/runtime.py",),
    )

    assert affected.run_all
    assert affected.names == ()
    assert "shared native-test" in affected.reasons[0]


def write_file(root, name, content=""):
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")


def test_header_closure_supplements_modules_across_projects_and_tracks_edits(tmp_path):
    header = "Engine/Source/Runtime/RenderCore/Public/Command.h"
    wrapper = "Engine/Source/Runtime/Other/Public/Wrapper.h"
    fixture = "Engine/Tests/Native/Private/Fixture.h"
    source = "Other/Tests/Native/Private/Feature.mm"
    original = registry(tmp_path)
    configured = replace(original, root=tmp_path, targets=original.targets + (
        target("OtherTests", project="Other", sources=(source,)),
        target("OptIn", kind="qualification", sources=(source,)),
    ), projects=original.projects + (NativeTestProject("Other", "Other/Other.dproject", "Other/Tests/Native"),))
    write_file(tmp_path, original.targets[0].sources[0], '#include "Command.h"')
    write_file(tmp_path, header)
    write_file(tmp_path, wrapper, '#include "Command.h"')
    write_file(tmp_path, fixture, '#include "Wrapper.h"\n#include "Fixture.h"')
    write_file(tmp_path, source, '# import <Private/Fixture.h>')
    result = analyze_affected_tests(configured, (header, fixture))
    assert result.names == ("CoreTests", "RenderContractTests", "RendererIntegrationTests", "OtherTests")
    assert "4 matched, +4" in result.decisions[0]
    assert "1 matched, +0" in result.decisions[1]
    assert analyze_affected_tests(configured, (fixture,)).names == ("OtherTests",)
    write_file(tmp_path, source)
    assert analyze_affected_tests(configured, (fixture,)).projects == ("Engine",)
    assert analyze_affected_tests(configured, (header,)).names == result.names[:-1]


def test_configuration_exclusion_is_exact_and_does_not_cancel_other_paths(tmp_path):
    source = "Engine/Tests/Native/Misc/Private/Unavailable.mm"
    configured = replace(registry(tmp_path), root=tmp_path, excluded_sources=(source,))
    write_file(tmp_path, source)
    write_file(tmp_path, configured.targets[0].sources[0])
    result = analyze_affected_tests(configured, (source, configured.targets[0].sources[0]))
    assert result.names == ("CoreTests",)
    assert "excluded by configuration" in result.decisions[0]
    assert not analyze_affected_tests(configured, (source,)).names
    assert analyze_affected_tests(configured, (source + ".cpp",)).projects == ("Engine",)
    available = replace(configured, excluded_sources=(), targets=(target("AppleTests", sources=(source,)),))
    assert analyze_affected_tests(available, (source,)).names == ("AppleTests",)
    write_file(tmp_path, configured.targets[0].sources[0], '#include "Unavailable.mm"')
    assert analyze_affected_tests(configured, (source,)).names == ("CoreTests",)
    write_file(tmp_path, configured.targets[0].sources[0])
    (tmp_path / source).unlink()
    assert analyze_affected_tests(configured, (source,)).projects == ("Engine",)


def test_fixture_ambiguity_retains_all_readers_and_deleted_header_falls_back(tmp_path):
    a = "Engine/Tests/Native/A/Shared.h"
    b = "Engine/Tests/Native/B/Shared.h"
    original = registry(tmp_path)
    second = "Engine/Tests/Native/B/Second.cpp"
    configured = replace(original, root=tmp_path, targets=original.targets + (
        target("SecondTests", sources=(second,)),
    ))
    write_file(tmp_path, a)
    write_file(tmp_path, b)
    write_file(tmp_path, original.targets[0].sources[0], '#include "A/Shared.h"')
    write_file(tmp_path, second, '#include "B/Shared.h"')
    assert analyze_affected_tests(configured, (a,)).names == ("CoreTests", "SecondTests")
    (tmp_path / a).unlink()
    assert analyze_affected_tests(configured, (a,)).projects == ("Engine",)


def test_included_translation_unit_keeps_both_consumers(tmp_path):
    original = registry(tmp_path)
    source = original.targets[0].sources[0]
    wrapper = "Engine/Tests/Native/Misc/Private/Wrapper.cpp"
    configured = replace(original, root=tmp_path, targets=original.targets + (
        target("WrapperTests", sources=(wrapper,)),
    ))
    write_file(tmp_path, source, '#include "Forward.h"')
    write_file(tmp_path, wrapper, '#include "CoreTests.cpp"')
    for path in (source, "Engine/Source/Runtime/Core/Public/Forward.h"):
        assert analyze_affected_tests(configured, (path,)).names == ("CoreTests", "WrapperTests")


def test_incomplete_index_cannot_drop_coverage(tmp_path):
    configured = replace(registry(tmp_path), root=tmp_path)
    result = analyze_affected_tests(configured, ("Engine/Source/Runtime/Core/Public/Name.h",))
    assert result.run_all
    assert "cannot read" in result.decisions[0]


def test_changed_path_discovery_combines_worktree_sets(monkeypatch, tmp_path: Path) -> None:
    outputs = iter(("tracked.cpp\0", "staged.cpp\0", "untracked.cpp\0"))
    monkeypatch.setattr(
        "durin_dev_tool.build.native_test_impact._run_git",
        lambda *_args, **_kwargs: next(outputs),
    )

    assert discover_changed_paths(tmp_path) == (
        "staged.cpp",
        "tracked.cpp",
        "untracked.cpp",
    )


def test_changed_path_discovery_uses_requested_base(monkeypatch, tmp_path: Path) -> None:
    calls: list[list[str]] = []

    def run_git(_root: Path, arguments: list[str], _operation: str) -> str:
        calls.append(arguments)
        return "base.cpp\0" if arguments[0] == "diff" else ""

    monkeypatch.setattr("durin_dev_tool.build.native_test_impact._run_git", run_git)

    assert discover_changed_paths(tmp_path, "origin/main") == ("base.cpp",)
    assert "--no-renames" in calls[0]
    assert calls[0][-2:] == ["origin/main", "--"]
    assert len(calls) == 2
