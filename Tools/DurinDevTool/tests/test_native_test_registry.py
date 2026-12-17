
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
    NativeTestRegistry,
    NativeTestTarget,
    load_native_test_registry,
    resolve_selection,
)


def target(
    name: str,
    *,
    kind: str = "ordinary",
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


@pytest.mark.parametrize("kind", ["contract", "feature", "integration", "infrastructure", "smoke"])
def test_unrecognized_kind_is_not_admitted(tmp_path, kind):
    with pytest.raises(BuildToolError, match="invalid kind"):
        load_source_registry(tmp_path, ["Private/Probe.cpp"], kind=kind)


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
                backends=("vulkan",),
            ),
            target("LaunchCrashTests", kind="characterization", domains=("launch",)),
            target("RendererQualificationTests", kind="qualification", domains=("renderer",)),
        ),
    )


@pytest.mark.parametrize("query", ["@viewport", "all", "EngineViewportTests", "LaunchCrashTests", "RendererQualificationTests"])
def test_listing_matches_execution_without_building(registry, query):
    import io
    from durin_dev_tool.build import operations
    from durin_dev_tool.build.output import BuildOutput
    from durin_dev_tool.build.requests import NativeTestRequest

    ordinary = ("EngineViewportTests", "MonaViewportTests", "VulkanViewportTests")
    expected = ordinary if query in ("@viewport", "all") else (query,)
    assert resolve_selection(registry, query).names == expected
    request = NativeTestRequest(test_operation="list", test_query=query)
    acquired = SimpleNamespace(request=request, context=SimpleNamespace(request=request))
    stream = io.StringIO()
    with mock.patch.object(operations, "load_native_test_registry", return_value=registry), mock.patch.object(
        operations, "execute_context"
    ) as execute:
        operations.dispatch_request(acquired, BuildOutput(color="never", stdout=stream), repository=mock.Mock())
    execute.assert_not_called()
    assert tuple(line.split("\t")[0] for line in stream.getvalue().splitlines() if "\t" in line) == expected


@pytest.mark.parametrize("expression", ["@launch", "@renderer", "@missing", "@", "@viewport+launch",
                                        "@domain=viewport", "@viewport,kind=ordinary", "fast-all", "Unknown"])
def test_invalid_or_empty_selection_never_expands(registry, expression):
    with pytest.raises(BuildToolError):
        resolve_selection(registry, expression)


def test_list_search_preserves_metadata_and_special_discovery(registry):
    assert filter_targets(registry) == registry.targets
    assert filter_targets(registry, "vulkan") == (registry.targets[2],)
    assert filter_targets(registry, "qualification") == (registry.targets[-1],)
    with pytest.raises(BuildToolError):
        filter_targets(registry, "@launch")


def test_private_source_report_selects_owned_seams(
    tmp_path: Path,
) -> None:
    private_source = replace(
        target("VulkanTests"),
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
        "schemaVersion": 7,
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


def load_source_registry(tmp_path, sources, excluded=(), *, kind="ordinary"):
    record = dict(name="ProbeTests", kind=kind, domains=["probe"], modules=[],
                  backends=[], stacks=[], resourceLocks=[], executionHost="direct",
                  resolvedExecutionHost="direct", sources=sources)
    document = dict(schemaVersion=7, excludedSources=excluded, identity=dict(sourceDir=str(tmp_path),
                    binaryDir=str(tmp_path), preset="debug"), targets=[record])
    (tmp_path / "DurinNativeTestRegistry.json").write_text(json.dumps(document))
    context = SimpleNamespace(preset=SimpleNamespace(name="debug"),
                              repository=SimpleNamespace(root=tmp_path))
    with mock.patch("durin_dev_tool.build.native_test_registry.preset_build_directory", return_value=tmp_path):
        return load_native_test_registry(context)
