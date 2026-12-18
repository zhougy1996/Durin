import json
import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.model.export_info import load_module_export_file


def test_cli_resolves_external_project_dependencies(tmp_path: Path):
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
        json.dumps({"ModuleName": producer, "ReflectHeaders": ["Public/Item.h"]}), encoding="utf-8",
    )

    headers = []
    for index in range(8):
        header = f"Public/ExternalType{index}.h"
        headers.append(header)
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
                "ReflectHeaders": headers,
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

    for name in (producer, module_name):
        subprocess.run(
            [sys.executable, "-m", "durin_header_tool", "generate_module_export_file",
             "-m", name, "--project-file", str(project_file), "--tool-fingerprint", "cli-export"],
            cwd=ROOT, check=True,
        )

    subprocess.run(
        [sys.executable, "-m", "durin_header_tool", "generate_reflection_files",
         "-m", module_name, "--project-file", str(project_file), "--tool-fingerprint", "cli-reflection"],
        cwd=ROOT, check=True,
    )

    previous_projects = dict(configs.project_config.PROJECT_CONFIGS)
    previous_modules = dict(configs.module_config.MODULE_CONFIGS)
    previous_enabled_modules = dict(configs.module_config.ENABLED_MODULES)
    try:
        configs.init_configs((project_file,))
        output = utils.get_module_dht_output_dir(module_name)
        export_info = load_module_export_file(utils.get_module_export_file_path(module_name))
        assert set(export_info.Symbols) == {
            f"External::FExternalType{index}" for index in range(8)
        }
        for index in range(8):
            source = (output / f"ExternalType{index}.gen.cpp").read_text(encoding="utf-8")
            assert "::External::Z_Construct_DStruct_FItem" in source

    finally:
        configs.project_config.PROJECT_CONFIGS.clear()
        configs.project_config.PROJECT_CONFIGS.update(previous_projects)
        configs.module_config.MODULE_CONFIGS.clear()
        configs.module_config.MODULE_CONFIGS.update(previous_modules)
        configs.module_config.ENABLED_MODULES.clear()
        configs.module_config.ENABLED_MODULES.update(previous_enabled_modules)
