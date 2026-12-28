"""Compute the shared Editor/Game Cook identity from the configured input set."""

import hashlib
from pathlib import Path

from durin_build.build_depfile import write_depfile

from .file_utils import file_sha256, write_if_changed


def generate(workspace: Path, inputs: Path, output: Path, header: Path, depfile: Path) -> None:
    version, abi, *paths = inputs.read_text(encoding="utf-8").splitlines()
    files = [Path(path) for path in paths]
    contract = hashlib.sha256(f"{version}\n{abi}\n".encode())
    for path in files:
        relative = path.relative_to(workspace).as_posix()
        digest = file_sha256(path)
        contract.update(f"{relative}:{digest}\n".encode())
    value = contract.hexdigest()
    write_depfile(depfile, output, files)
    write_if_changed(header, f'#pragma once\n#define DURIN_COOK_COMPATIBILITY "{value}"\n')
    write_if_changed(output, value + "\n")
