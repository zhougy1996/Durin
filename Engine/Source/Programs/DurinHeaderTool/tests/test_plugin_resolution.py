import json
import sys

import pytest

from plugin_cases import CASES, DATA, DEPENDENCY_EDITOR, ROOT, write_case

sys.path.insert(0, str(ROOT / "Engine/Source/Programs/DurinBuild"))

from durin_build.descriptor_context import DescriptorContext
from durin_build.json_contract import SCHEMA_DIR, schema_validator
from durin_build.plugin_config import canonical, resolve_plugins
from durin_build.workspace import load_workspace_manifest

PROJECTS = json.loads((DATA / "Projects.json").read_text(encoding="utf-8"))["Cases"]


def test_project_plugin_dependencies_preserve_order(tmp_path):
    path = tmp_path / "Game.dproject"
    path.write_text('{"ProjectName":"Game","PluginDependencies":["Water","_Base2"]}')
    assert DescriptorContext().load_project(path).plugin_dependencies == ("Water", "_Base2")


@pytest.mark.parametrize("case", CASES, ids=lambda case: case["Name"])
def test_shared_native_and_python_contract(case, tmp_path):
    write_case(tmp_path, case["Files"].items())
    args = (tmp_path / "Engine", tmp_path / "Game/Game.dproject")
    kwargs = dict(runtime_variant=case["Variant"], platform=case.get("Platform", "Win64"))
    if "Error" in case:
        with pytest.raises(ValueError) as caught:
            resolve_plugins(*args, **kwargs)
        message = str(caught.value)
        assert case["Error"] in message and str(tmp_path) in message
        if "Chain" in case:
            assert case["Chain"] in message
    else:
        manifest, locations = resolve_plugins(*args, **kwargs)
        assert canonical(manifest) == case["Manifest"]
        assert all(path.is_absolute() for path in locations.values())
        schema_validator(SCHEMA_DIR / "durin-plugin-selection.schema.json").validate(manifest)


@pytest.mark.parametrize("variant, enabled, modules", [
    ("DurinGame", None, []),
    ("DurinEditor", False, []),
    ("DurinGame", True, ["Water"]),
    ("DurinEditor", True, ["Water", "WaterEditor"]),
])
def test_builtin_water_selection_against_engine_graph(tmp_path, variant, enabled, modules):
    project = tmp_path / "Game.dproject"
    project.write_text('{"ProjectName":"Game"}')
    if enabled is not None:
        (tmp_path / "Configs").mkdir()
        (tmp_path / "Configs/Plugins.json").write_text(json.dumps({"Plugins": {"Water": enabled}}))
    selection, _ = resolve_plugins(
        ROOT / "Engine", project, runtime_variant=variant,
        project_files=[entry.path for entry in load_workspace_manifest(ROOT)],
    )
    assert [item["Name"] for item in selection["Modules"]] == modules


@pytest.mark.parametrize("case", PROJECTS, ids=lambda case: case["Name"])
def test_shared_project_descriptor_contract(case, tmp_path):
    path = tmp_path / "Fixture.dproject"
    path.write_text(case["Source"], encoding="utf-8")
    context = DescriptorContext()
    if not case["Valid"]:
        with pytest.raises(ValueError):
            context.load_project(path)
        return
    project = context.load_project(path)
    for variant in ("Game", "Editor"):
        assert project.get_enabled_root_modules("Durin" + variant) == case[variant]


def test_build_manifest_requires_complete_native_identity():
    validator = schema_validator(SCHEMA_DIR / "durin-plugin-build.schema.json")
    identity = dict(EngineBuild="revision", Platform="Win64", Architecture="x64",
                    Configuration="Debug", RuntimeVariant="DurinGame", ToolchainABI="msvc-profile")
    binary = dict(Module="Water", Owner="Water", Path="Runtime/Water.dll", RuntimeDependencies=[])
    inventory = dict(SchemaVersion=2, Inputs=[], Identity=identity, Binaries=[binary])
    validator.validate(inventory)
    for field in identity:
        incomplete = {key: value for key, value in identity.items() if key != field}
        assert not validator.is_valid({**inventory, "Identity": incomplete}), field
    for path in ("../Escape.dll", "D:/Escape.dll", "/Escape.dll", "Runtime/../Escape.dll", "Runtime\\Escape.dll"):
        binary["Path"] = path
        assert not validator.is_valid(inventory), path


def test_input_order_and_relocation_do_not_change_selection(tmp_path):
    first, second = tmp_path / "First", tmp_path / "Second"
    write_case(first, DEPENDENCY_EDITOR.items())
    write_case(second, reversed(DEPENDENCY_EDITOR.items()))

    def selection(root):
        return resolve_plugins(root / "Engine", root / "Game/Game.dproject")[0]

    original = selection(first)
    assert selection(second) == original
    descriptor = second / "Game/Plugins/Water/Water.dplugin"
    descriptor.write_bytes(descriptor.read_bytes() + b"\n")
    assert selection(second)["Fingerprint"] != original["Fingerprint"]


def test_discovery_rejects_symbolic_root(tmp_path):
    engine = tmp_path / "Engine"
    engine.mkdir()
    project = engine / "Engine.dproject"
    project.write_text('{"ProjectName":"Engine"}')
    (engine / "BuiltinPlugins.json").write_text('{"Descriptors":["Probe.dplugin"]}')
    target = tmp_path / "Outside"
    target.mkdir()
    try:
        (engine / "Plugins").symlink_to(target, target_is_directory=True)
    except OSError:
        pytest.skip("symbolic link creation unavailable")
    with pytest.raises(ValueError, match="symbolic"):
        resolve_plugins(engine, project)
