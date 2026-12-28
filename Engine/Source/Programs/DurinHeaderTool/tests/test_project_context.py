import json
import subprocess
import sys
from pathlib import Path

import pytest


ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.model.export_info import load_module_export_file


@pytest.mark.parametrize("configured", [False, True])
def test_cli_resolves_external_project_dependencies(tmp_path: Path, configured):
    project_name = "ExternalProject"
    module_name = "ExternalModule"
    module_dir = tmp_path / "Source" / module_name
    public_dir = module_dir / "Public"
    public_dir.mkdir(parents=True)

    producer = "ExternalTypes"
    producer_dir = tmp_path / "Source" / producer
    (producer_dir / "Public").mkdir(parents=True)
    (producer_dir / "Public/Item.h").write_text(
        "namespace External { DSTRUCT() struct FItem { GENERATED_BODY() DPROPERTY() int32 Count; }; }",
        encoding="utf-8",
    )
    (producer_dir / f"{producer}.dmodule").write_text(
        json.dumps({"ModuleName": producer}), encoding="utf-8",
    )

    for index in range(8):
        header = f"Public/ExternalType{index}.h"
        (module_dir / header).write_text(
            f"""#pragma once

namespace External
{{
    DSTRUCT()
    struct FExternalType{index}
    {{
        GENERATED_BODY()
        DPROPERTY() std::vector<FItem> Items;
    }};
}}
""",
            encoding="utf-8",
        )

    (module_dir / f"{module_name}.dmodule").write_text(
        json.dumps(
            {
                "ModuleName": module_name,
                "PublicDependencies": [producer],
            }
        ),
        encoding="utf-8",
    )
    project_file = tmp_path / f"{project_name}.dproject"
    project_file.write_text(
        json.dumps(
            {
                "ProjectName": project_name,
                "ModuleDirs": {module_name: f"Source/{module_name}", producer: f"Source/{producer}"},
            }
        ),
        encoding="utf-8",
    )

    command = [sys.executable, "-m", "durin_header_tool"]
    context = ["--project-file", str(project_file)]
    if configured:
        manifest = tmp_path / "DHTDiscovery.json"
        subprocess.run([*command, "prepare_project_build", "-p", str(project_file),
                        "--discovery", str(manifest)], cwd=ROOT, check=True)
        # Configured generation needs neither project descriptors nor jsonschema.
        command.insert(1, "-S")
        context = ["--discovery", str(manifest)]
        mismatch = subprocess.run([*command, "generate_module_export_file", "-m", producer,
                                   *context, "--runtime-variant", "DurinGame"],
                                  cwd=ROOT, capture_output=True, text=True)
        assert mismatch.returncode and "Reconfigure the CMake tree" in mismatch.stderr

    export_args = context if configured else [*context, "--tool-fingerprint", "cli-export"]
    reflection_args = context if configured else [*context, "--tool-fingerprint", "cli-reflection"]
    for name in (producer, module_name):
        subprocess.run(
            [*command, "generate_module_export_file", "-m", name, *export_args],
            cwd=ROOT, check=True,
        )

    subprocess.run(
        [*command, "generate_reflection_files", "-m", module_name, *reflection_args],
        cwd=ROOT, check=True,
    )

    previous_workspace = configs.project_config.WORKSPACE
    previous_modules = dict(configs.module_config.MODULE_CONFIGS)
    previous_enabled_modules = dict(configs.module_config.ENABLED_MODULES)
    try:
        configs.init_configs((project_file,))
        from durin_header_tool.discovery import discover
        discover([producer, module_name])
        output = utils.get_module_dht_output_dir(module_name)
        export_info = load_module_export_file(utils.get_module_export_file_path(module_name))
        assert set(export_info.Symbols) == {
            f"External::FExternalType{index}" for index in range(8)
        }
        for index in range(8):
            source = (output / f"ExternalType{index}.gen.cpp").read_text(encoding="utf-8")
            assert "::External::Z_Construct_DStruct_FItem" in source

    finally:
        configs.project_config.WORKSPACE = previous_workspace
        configs.module_config.MODULE_CONFIGS.clear()
        configs.module_config.MODULE_CONFIGS.update(previous_modules)
        configs.module_config.ENABLED_MODULES.clear()
        configs.module_config.ENABLED_MODULES.update(previous_enabled_modules)


def test_ordinary_module_lookup_is_lazy_and_checks_registration(tmp_path, monkeypatch):
    engine = tmp_path / "Engine.dproject"
    engine.write_text(json.dumps({
        "ProjectName": "Engine", "BaseModules": [],
        "ModuleDirs": {"Probe": "Source/Probe", "Unused": "Source/Unused"},
    }))
    monkeypatch.setattr(configs.environment, "DURIN_ENGINE_PROJECT_DIR", tmp_path)
    monkeypatch.setattr(configs.project_config, "WORKSPACE", configs.WorkspaceIndex(()))
    monkeypatch.setattr(configs.module_config, "MODULE_CONFIGS", {})
    monkeypatch.setattr(configs.module_config, "ENABLED_MODULES", {})
    from durin_header_tool.config import plugin_build
    monkeypatch.setattr(plugin_build, "BUILD_RESULTS", {})

    configs.init_configs()
    assert configs.find_module("Probe") == "Engine"
    assert not configs.is_module_enabled_for_active_runtime_variant("Unknown")
    assert not configs.is_module_enabled_for_active_runtime_variant("probe")
    with pytest.raises(ValueError, match="not found"):
        configs.get_module_config("Unknown")
    assert configs.module_config.MODULE_CONFIGS == {}
    path = tmp_path / "Source/Probe/Probe.dmodule"
    path.parent.mkdir(parents=True)
    path.write_text('{"ModuleName":"Unused"}')
    with pytest.raises(ValueError, match="ModuleName mismatch"):
        configs.is_module_enabled_for_active_runtime_variant("Probe")
    assert configs.module_config.MODULE_CONFIGS == {}
    path.write_text('{"ModuleName":"Probe"}')
    assert configs.get_module_config("Probe").owning_project == "Engine"
    assert list(configs.module_config.MODULE_CONFIGS) == ["Probe"]

    other = tmp_path / "Other.dproject"
    other.write_text('{"ProjectName":"Other","ModuleDirs":{"unused":"Other"}}')
    with pytest.raises(ValueError, match="Duplicate module name"):
        configs.init_configs([other])
