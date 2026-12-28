import json
from pathlib import Path
from typing import Any

from durin_build.descriptor_context import DescriptorContext
from durin_build.json_contract import SCHEMA_DIR


def load_json_descriptor(
    file_path: Path, schema_file_name: str, *, descriptors: DescriptorContext | None = None,
) -> dict[str, Any]:
    if Path(schema_file_name).name != schema_file_name:
        raise ValueError(f'Invalid descriptor schema name "{schema_file_name}".')
    if descriptors is None:
        descriptors = DescriptorContext()
    return descriptors.read(file_path, schema_path=SCHEMA_DIR / schema_file_name).data


def load_json_file(file_path: Path) -> dict[str, Any]:
    if not file_path.exists():
        raise FileNotFoundError(f"File {file_path} does not exist.")

    with open(file_path, "r", encoding="utf-8") as f:
        data = json.load(f)

    return data
