"""Configure owns the graph. Build-time DHT commands consume only its reflection inputs."""
import hashlib
import json
from pathlib import Path

from durin_header_tool import config, io


def _identity(manifest: bytes) -> dict:
    return {
        "Platform": config.ARCH,
        "RuntimeVariant": config.RUNTIME_VARIANT,
        "Tool": config.TOOL_FINGERPRINT,
        "Discovery": hashlib.sha256(manifest).hexdigest(),
    }


def save_generation_context(manifest: Path, enabled) -> None:
    modules = {}
    for name in enabled:
        module = config.get_module_config(name)
        if module.has_export_file():
            modules[name] = {
                "Directory": module.module_dir.as_posix(),
                "Project": module.owning_project,
                "Plugin": module.owning_plugin,
                "Exports": config.collect_all_dependent_module_with_export_file(name),
            }
    context = {
        "Identity": _identity(manifest.read_bytes()),
        "ProjectFiles": {p.name: p.path.as_posix()
                         for p in config.project_config.WORKSPACE.projects},
        "Modules": modules,
    }
    io.generate_file(manifest.with_name("DHTContext.json"), json.dumps(context, sort_keys=True, indent=2) + "\n")


def load_generation_context(manifest: Path, target: str) -> None:
    path = manifest.with_name("DHTContext.json")
    try:
        context = json.loads(path.read_bytes())
        data = manifest.read_bytes()
        if context["Identity"] != _identity(data):
            raise ValueError("platform, runtime variant, tool or discovery manifest changed")
        headers = json.loads(data)
        projects = {
            name: config.ProjectDescriptor(name=name, path=Path(project_file))
            for name, project_file in context["ProjectFiles"].items()
        }
        workspace = config.WorkspaceIndex(projects.values())
        modules = {}
        for name, record in context["Modules"].items():
            owner = record["Project"]
            exports = record["Exports"]
            if (owner not in projects or not headers[name] or not isinstance(exports, list)
                    or name not in exports or not set(exports) <= context["Modules"].keys()):
                raise ValueError(f"incomplete reflection inputs for {name}")
            modules[name] = config.DurinModuleConfig(
                module_name=name, module_dir=Path(record["Directory"]),
                owning_project=owner, owning_plugin=record["Plugin"],
                reflect_headers=headers[name], resolved_exports=exports,
            )
        if target not in modules:
            raise ValueError(f"missing reflected module {target}")
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
        raise ValueError(f"Invalid DHT context {path}: {error}. Reconfigure the CMake tree.") from error

    config.project_config.WORKSPACE = workspace
    config.module_config.ENABLED_MODULES.clear()
    config.module_config.MODULE_CONFIGS.clear()
    config.module_config.MODULE_CONFIGS.update(modules)
