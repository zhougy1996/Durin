import json
import multiprocessing
import subprocess
import sys
from concurrent.futures import ProcessPoolExecutor
from functools import partial
from pathlib import Path
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.generators import module_export_file_generator as export_generator
from durin_header_tool.generators import module_reflection_files_generator as reflection_generator
from durin_header_tool.model.export_info import load_module_export_file


def test_spawn_workers_load_external_project_for_eight_headers(tmp_path: Path):
    project_name = "SpawnWorkerProject"
    module_name = "SpawnWorkerModule"
    module_dir = tmp_path / "Source" / module_name
    public_dir = module_dir / "Public"
    public_dir.mkdir(parents=True)

    producer = "SpawnTypes"
    producer_dir = tmp_path / "Source" / producer
    (producer_dir / "Public").mkdir(parents=True)
    (producer_dir / "Public/Item.h").write_text(
        "namespace SpawnWorker { DSTRUCT() struct FItem { GENERATED_BODY() DPROPERTY() int32 Count; }; }",
        encoding="utf-8",
    )
    (producer_dir / f"{producer}.dmodule").write_text(
        json.dumps({"ModuleName": producer, "ReflectHeaders": ["Public/Item.h"]}), encoding="utf-8",
    )

    headers = []
    for index in range(8):
        header = f"Public/SpawnType{index}.h"
        headers.append(header)
        (module_dir / header).write_text(
            f"""#pragma once

namespace SpawnWorker
{{
    DSTRUCT()
    struct FSpawnType{index}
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

    # Exercise the real CLI and spawned workers with the same project configuration.
    for name in (producer, module_name):
        subprocess.run(
            [sys.executable, "-m", "durin_header_tool", "generate_module_export_file",
             "-m", name, "--project-file", str(project_file), "--workers", "2", "--tool-fingerprint", "cli-export"],
            cwd=ROOT, check=True,
        )

    # Force a fresh parse in each mode.
    for workers in ("1", "2"):
        subprocess.run(
            [sys.executable, "-m", "durin_header_tool", "generate_reflection_files",
             "-m", module_name, "--project-file", str(project_file), "--workers", workers,
             "--tool-fingerprint", "cli-reflection-" + workers],
            cwd=ROOT, check=True,
        )

    previous_projects = dict(configs.project_config.PROJECT_CONFIGS)
    previous_modules = dict(configs.module_config.MODULE_CONFIGS)
    previous_enabled_modules = dict(configs.module_config.ENABLED_MODULES)
    try:
        configs.init_configs((project_file,))
        export_generator.generate_module_export_file(producer)
        spawn_executor = partial(
            ProcessPoolExecutor,
            mp_context=multiprocessing.get_context("spawn"),
        )
        with mock.patch.object(
            export_generator,
            "ProcessPoolExecutor",
            spawn_executor,
        ):
            export_generator.generate_module_export_file(module_name, max_workers=2)

        with mock.patch.object(
            reflection_generator,
            "ProcessPoolExecutor",
            spawn_executor,
        ):
            reflection_generator.generate_reflection_files(module_name, max_workers=2)

        output = utils.get_module_dht_output_dir(module_name)
        export_info = load_module_export_file(utils.get_module_export_file_path(module_name))
        assert set(export_info.Symbols) == {
            f"SpawnWorker::FSpawnType{index}" for index in range(8)
        }
        for index in range(8):
            source = (output / f"SpawnType{index}.gen.cpp").read_text(encoding="utf-8")
            assert "::SpawnWorker::Z_Construct_DStruct_FItem" in source

        # Give the serial run a cold consumer cache and the same producer export.
        parallel = tmp_path / "parallel"
        output.rename(parallel)
        utils.get_module_dht_state_dir(module_name).rename(tmp_path / "parallel-state")
        export_generator.generate_module_export_file(module_name, max_workers=1)
        with mock.patch.object(reflection_generator, "_WORKER_SYMBOLS", None):
            reflection_generator.generate_reflection_files(module_name, max_workers=1)
        assert {file.name: file.read_bytes() for file in output.iterdir()} == {
            file.name: file.read_bytes() for file in parallel.iterdir()
        }
    finally:
        configs.project_config.PROJECT_CONFIGS.clear()
        configs.project_config.PROJECT_CONFIGS.update(previous_projects)
        configs.module_config.MODULE_CONFIGS.clear()
        configs.module_config.MODULE_CONFIGS.update(previous_modules)
        configs.module_config.ENABLED_MODULES.clear()
        configs.module_config.ENABLED_MODULES.update(previous_enabled_modules)
