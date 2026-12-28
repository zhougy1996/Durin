"""DHT project loading and per-invocation module ownership."""
from pathlib import Path

from durin_build.project_config import PROJECT_SCHEMA, ProjectDescriptor
from durin_header_tool.io.json_helper import load_json_descriptor


def read_project_descriptor(path: Path) -> ProjectDescriptor:
    path = path.resolve()
    return ProjectDescriptor.from_data(path, load_json_descriptor(path, PROJECT_SCHEMA))


PROJECT_CONFIGS: dict[str, ProjectDescriptor] = {}


def load_project_config_file(project_config_file_path: Path) -> ProjectDescriptor:
    project_config = read_project_descriptor(project_config_file_path)
    existing = PROJECT_CONFIGS.get(project_config.name)
    if existing is not None and existing.path != project_config.path:
        raise ValueError(
            f"Duplicate project name '{project_config.name}' in "
            f"'{existing.path}' and '{project_config.path}'."
        )
    PROJECT_CONFIGS[project_config.name] = project_config
    return project_config


def get_project_config(project_name: str) -> ProjectDescriptor:
    if project_name in PROJECT_CONFIGS:
        return PROJECT_CONFIGS[project_name]
    raise ValueError(f"Project '{project_name}' was not supplied to DHT.")


def find_module(module_name: str) -> str:
    for project_name, project_config in PROJECT_CONFIGS.items():
        if module_name in project_config.module_dirs:
            return project_name
    raise ValueError(f"Module '{module_name}' not found in any project.")
