
import json
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

import pytest

REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
from durin_dev_tool.build.errors import BuildToolError
from durin_dev_tool.build.native_test_registry import (
    filter_targets,
    is_test_set_selection,
    NativeTestRegistry,
    NativeTestTarget,
    load_native_test_registry,
    resolve_selection,
)


def target(
    name: str,
    *,
    kind: str = "feature",
    domains: tuple[str, ...] = ("viewport",),
    modules: tuple[str, ...] = ("engine",),
    backends: tuple[str, ...] = (),
) -> NativeTestTarget:
    return NativeTestTarget(
        name=name,
        kind=kind,
        domains=domains,
        modules=modules,
        backends=backends,
        stacks=(),
        execution_host="direct",
        resolved_execution_host="direct",
        resource_locks=(),
        heavy_runtime=False,
        private_source_owner="",
        private_source_rationale="",
    )


@pytest.fixture
def registry(tmp_path: Path) -> NativeTestRegistry:
    return NativeTestRegistry(
        tmp_path / "registry.json",
        "debug",
        (
            target("EngineViewportTests"),
            target("MonaViewportTests", modules=("mona",)),
            target(
                "VulkanViewportTests",
                kind="integration",
                backends=("vulkan",),
            ),
            target("LaunchCrashTests", kind="characterization", domains=("launch",)),
            target("RendererQualificationTests", kind="qualification", domains=("renderer",)),
        ),
    )


def test_selector_unions_within_dimension_and_intersects_dimensions(
    registry: NativeTestRegistry,
) -> None:
    resolved = resolve_selection(
        registry,
        "@kind=feature+integration,domain=viewport,backend=vulkan",
    )
    assert resolved.names == ("VulkanViewportTests",)
    assert "kind=feature + integration" in resolved.explanation


def test_domain_shorthand_and_exact_target_precedence(registry: NativeTestRegistry) -> None:
    assert resolve_selection(registry, "@viewport").names == (
        "EngineViewportTests",
        "MonaViewportTests",
        "VulkanViewportTests",
    )
    assert resolve_selection(registry, "MonaViewportTests").explanation == "exact target name"


def test_fast_all_profile_excludes_integration_and_explicit_admission_kinds(
    registry: NativeTestRegistry,
) -> None:
    resolved = resolve_selection(registry, "fast-all")
    assert resolved.names == ("EngineViewportTests", "MonaViewportTests")
    assert "integration excluded" in resolved.explanation
    assert is_test_set_selection("fast-all")
    assert is_test_set_selection("@viewport")
    assert not is_test_set_selection("EngineViewportTests")


def test_empty_and_characterization_selections_are_explicit(
    registry: NativeTestRegistry,
) -> None:
    with pytest.raises(BuildToolError, match="matched no configured targets"):
        resolve_selection(registry, "@domain=missing")
    with pytest.raises(BuildToolError, match="characterization-only"):
        resolve_selection(registry, "LaunchCrashTests")
    assert resolve_selection(
        registry,
        "@kind=characterization",
        admit_characterization=True,
    ).names == ("LaunchCrashTests",)


def test_all_selects_only_ordinary_targets(registry: NativeTestRegistry) -> None:
    assert resolve_selection(registry, "all").names == (
        "EngineViewportTests", "MonaViewportTests", "VulkanViewportTests",
    )
    with pytest.raises(BuildToolError, match="matched no configured targets"):
        resolve_selection(replace(registry, targets=()), "all")


@pytest.mark.parametrize("expression,mode,filter_text,expected", [
    ("EngineViewportTests", "routine", "Suite.Case", ("EngineViewportTests",)),
    ("@viewport", "isolation", "Suite.*", ("EngineViewportTests", "MonaViewportTests", "VulkanViewportTests")),
    ("fast-all", "routine", "", ("EngineViewportTests", "MonaViewportTests")),
    ("all", "routine", "", ("EngineViewportTests", "MonaViewportTests", "VulkanViewportTests")),
    ("@kind=qualification", "qualification", "", ("RendererQualificationTests",)),
    ("LaunchCrashTests", "characterization", "", ("LaunchCrashTests",)),
])
def test_explanation_resolves_execution_policy_without_running(
    registry: NativeTestRegistry, expression: str, mode: str, filter_text: str, expected: tuple[str, ...],
) -> None:
    import io
    from durin_dev_tool.build import operations
    from durin_dev_tool.build.models import TestMode
    from durin_dev_tool.build.output import BuildOutput
    from durin_dev_tool.build.requests import NativeTestRequest

    request = NativeTestRequest(target=expression, test_mode=TestMode(mode), test_filter=filter_text, test_explain=True)
    acquired = SimpleNamespace(request=request, context=SimpleNamespace(request=request))
    stream = io.StringIO()
    with mock.patch.object(operations, "load_native_test_registry", return_value=registry), \
         mock.patch.object(operations, "execute_context") as execute:
        operations.dispatch_request(acquired, BuildOutput(color="never", stdout=stream), repository=mock.Mock())
    execute.assert_not_called()
    rendered = stream.getvalue()
    assert tuple(line.split("\t")[0] for line in rendered.splitlines() if "\t" in line) == expected
    assert f"Execution mode: {mode}" in rendered
    if filter_text:
        assert f"GoogleTest filter: {filter_text}" in rendered


def test_explanation_does_not_admit_special_targets_without_mode(registry: NativeTestRegistry) -> None:
    import io
    from durin_dev_tool.build import operations
    from durin_dev_tool.build.output import BuildOutput
    from durin_dev_tool.build.requests import NativeTestRequest

    for name in ("LaunchCrashTests", "RendererQualificationTests"):
        request = NativeTestRequest(target=name, test_explain=True)
        acquired = SimpleNamespace(request=request, context=SimpleNamespace(request=request))
        with mock.patch.object(operations, "load_native_test_registry", return_value=registry), \
             mock.patch.object(operations, "execute_context") as execute, \
             pytest.raises(BuildToolError, match="-only"):
            operations.dispatch_request(acquired, BuildOutput(color="never", stdout=io.StringIO()), repository=mock.Mock())
        execute.assert_not_called()


def test_qualification_selections_are_explicit(
    registry: NativeTestRegistry,
) -> None:
    with pytest.raises(BuildToolError, match="qualification-only"):
        resolve_selection(registry, "RendererQualificationTests")
    assert resolve_selection(
        registry,
        "@kind=qualification",
        admit_qualification=True,
    ).names == ("RendererQualificationTests",)


def test_private_source_report_selects_owned_seams(
    tmp_path: Path,
) -> None:
    private_source = replace(
        target("VulkanTests", kind="integration"),
        private_source_owner="RenderCore",
        private_source_rationale="Owned shader compiler seam.",
    )
    private_source_registry = NativeTestRegistry(
        tmp_path / "registry.json",
        "debug",
        (target("StructuredTests"), private_source),
    )
    assert tuple(
        item.name for item in filter_targets(private_source_registry, "private-sources")
    ) == (
        "VulkanTests",
    )
    completed_registry = replace(
        private_source_registry,
        targets=(target("StructuredTests"),),
    )
    assert filter_targets(completed_registry, "private-sources") == ()


def test_registry_loader_rejects_wrong_preset_identity(tmp_path: Path) -> None:
    document = {
        "schemaVersion": 6,
        "identity": {
            "sourceDir": str(REPOSITORY_ROOT),
            "binaryDir": str(tmp_path),
            "preset": "release",
            "configuration": "Debug",
        },
        "targets": [],
    }
    (tmp_path / "DurinNativeTestRegistry.json").write_text(
        json.dumps(document), encoding="utf-8"
    )
    context = SimpleNamespace(preset=SimpleNamespace(name="debug"))
    with mock.patch(
        "durin_dev_tool.build.native_test_registry.preset_build_directory",
        return_value=tmp_path,
    ):
        with pytest.raises(BuildToolError, match="does not match"):
            load_native_test_registry(context)  # type: ignore[arg-type]


@pytest.mark.parametrize("sources", [
    ["../Outside.cpp"], ["/Absolute.cpp"], ["C:/Absolute.cpp"],
    ["Engine\\Tests\\Case.cpp"], ["Engine/./Tests/Case.cpp"],
    ["Engine/Tests/Case.h"], ["B.cpp", "A.cpp"], ["A.cpp", "A.cpp"], None,
])
def test_registry_loader_rejects_invalid_source_map(tmp_path, sources):
    with pytest.raises(BuildToolError, match="source"):
        load_source_registry(tmp_path, sources)


def test_registry_loader_preserves_sorted_relative_source_paths(tmp_path):
    sources = ["Engine/Source/Runtime/Renderer/Private/Seam.cpp",
               "Engine/Tests/Native/EngineTests/Private/UnrelatedName.cpp"]
    assert load_source_registry(tmp_path, sources).targets[0].sources == tuple(sources)


def test_registry_loader_validates_configuration_exclusions(tmp_path):
    assert load_source_registry(tmp_path, [], ["A.mm"]).excluded_sources == ("A.mm",)
    with pytest.raises(BuildToolError, match="source"):
        load_source_registry(tmp_path, [], ["../A.cpp"])
    with pytest.raises(BuildToolError, match="also listed"):
        load_source_registry(tmp_path, ["A.cpp"], ["A.cpp"])


def load_source_registry(tmp_path, sources, excluded=()):
    record = dict(name="ProbeTests", kind="feature", domains=["probe"], modules=[],
                  backends=[], stacks=[], resourceLocks=[], executionHost="direct",
                  resolvedExecutionHost="direct", sources=sources)
    document = dict(schemaVersion=6, excludedSources=excluded, identity=dict(sourceDir=str(tmp_path),
                    binaryDir=str(tmp_path), preset="debug"), targets=[record])
    (tmp_path / "DurinNativeTestRegistry.json").write_text(json.dumps(document))
    context = SimpleNamespace(preset=SimpleNamespace(name="debug"),
                              repository=SimpleNamespace(root=tmp_path))
    with mock.patch("durin_dev_tool.build.native_test_registry.preset_build_directory", return_value=tmp_path):
        return load_native_test_registry(context)
