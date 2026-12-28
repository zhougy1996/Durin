
import json
import subprocess
import sys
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
        resource_locks=(),
        private_source_owner="",
    )


@pytest.mark.parametrize("kind", ["contract", "feature", "integration", "infrastructure", "smoke"])
def test_unrecognized_kind_is_not_admitted(tmp_path, kind):
    with pytest.raises(BuildToolError, match="invalid kind"):
        load_registry(tmp_path, kind=kind)


@pytest.fixture
def registry() -> NativeTestRegistry:
    return NativeTestRegistry(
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
    assert tuple(item.name for item in resolve_selection(registry, (query,))) == expected
    request = NativeTestRequest(test_query=query)
    acquired = SimpleNamespace(request=request, context=SimpleNamespace(request=request))
    stream = io.StringIO()
    with mock.patch.object(operations, "load_native_test_registry", return_value=registry), mock.patch.object(
        operations, "execute_context"
    ) as execute:
        operations.dispatch_request(acquired, BuildOutput(color="never", stdout=stream), repository=mock.Mock())
    execute.assert_not_called()
    assert tuple(line.split("\t")[0] for line in stream.getvalue().splitlines() if "\t" in line) == expected


@pytest.mark.parametrize("expression", ["@launch", "@renderer", "@missing", "@", "@viewport+launch",
                                        "@domain=viewport", "@viewport,kind=ordinary", "Unknown"])
def test_invalid_or_empty_selection_never_expands(registry, expression):
    with pytest.raises(BuildToolError):
        resolve_selection(registry, (expression,))


def test_list_search_preserves_metadata_and_special_discovery(registry):
    assert filter_targets(registry) == registry.targets
    assert filter_targets(registry, "vulkan") == (registry.targets[2],)
    assert filter_targets(registry, "qualification") == (registry.targets[-1],)
    with pytest.raises(BuildToolError):
        filter_targets(registry, "@launch")


def test_private_source_report_selects_owned_seams() -> None:
    private_source = replace(
        target("VulkanTests"),
        private_source_owner="RenderCore",
    )
    private_source_registry = NativeTestRegistry(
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
        "schemaVersion": 10,
        "identity": {
            "sourceDir": str(REPOSITORY_ROOT),
            "binaryDir": str(tmp_path),
            "preset": "release",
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


def test_registry_loader_reads_selection_and_listing_metadata(tmp_path):
    registry = load_registry(tmp_path)
    assert registry.targets == (target("ProbeTests", domains=("probe",), modules=()),)


def test_published_registry_survives_invalid_batch(tmp_path):
    records = tmp_path / "declarations.tsv"
    output = tmp_path / "DurinNativeTestRegistry.json"
    command = [
        sys.executable, REPOSITORY_ROOT / "Engine/Source/Programs/DurinBuildTool/durin_build_tool/__main__.py",
        "native-test-registry", "--records", records, "--output", output,
        "--source-dir", tmp_path, "--binary-dir", tmp_path, "--preset", "debug",
    ]
    valid = (
        f"target\tWorldTests\tordinary\tWorld;Core\tEngine\tVulkan\tdurin-gpu\tRenderCore\t{tmp_path}\t\t\tWorld.cpp\n"
        f"target\tCoreTests\tqualification\tCore\t\t\t\t\t{tmp_path}\t\t\tCore.mm\n"
        f"inventory\t{tmp_path}\tWorld.cpp;Core.mm\n"
    )
    records.write_text(valid, encoding="utf-8")
    subprocess.run(command, check=True)
    context = SimpleNamespace(preset=SimpleNamespace(name="debug"), repository=SimpleNamespace(root=tmp_path))
    with mock.patch("durin_dev_tool.build.native_test_registry.preset_build_directory", return_value=tmp_path):
        assert load_native_test_registry(context).targets == (
            target("CoreTests", kind="qualification", domains=("core",), modules=()),
            replace(target("WorldTests", domains=("core", "world"), backends=("vulkan",)),
                    resource_locks=("durin-gpu",), private_source_owner="RenderCore"),
        )
    previous = output.read_bytes()
    for modules, error in (("Engine;ENGINE", "duplicate value 'engine'"), ("Engine", "assigned to both")):
        duplicate = f"target\tBadTests\tordinary\tCore\t{modules}\t\t\t\t{tmp_path}\t\t\t./Core.mm\n"
        records.write_text(valid + duplicate, encoding="utf-8")
        result = subprocess.run(command, capture_output=True, text=True)
        assert result.returncode != 0 and error in result.stderr
        assert "Traceback" not in result.stderr
        assert output.read_bytes() == previous


def test_registry_loader_rejects_old_schema(tmp_path):
    with pytest.raises(BuildToolError, match="unsupported schema"):
        load_registry(tmp_path, version=9)


def load_registry(tmp_path, *, kind="ordinary", version=10):
    record = dict(name="ProbeTests", kind=kind, domains=["probe"], modules=[],
                  backends=[], resourceLocks=[])
    document = dict(schemaVersion=version, identity=dict(sourceDir=str(tmp_path),
                    binaryDir=str(tmp_path), preset="debug"), targets=[record])
    (tmp_path / "DurinNativeTestRegistry.json").write_text(json.dumps(document))
    context = SimpleNamespace(preset=SimpleNamespace(name="debug"),
                              repository=SimpleNamespace(root=tmp_path))
    with mock.patch("durin_dev_tool.build.native_test_registry.preset_build_directory", return_value=tmp_path):
        return load_native_test_registry(context)
