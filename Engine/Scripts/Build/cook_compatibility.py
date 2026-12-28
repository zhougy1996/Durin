"""Compute the shared Editor/Game Cook identity from the configured input set."""

import argparse
import hashlib
from pathlib import Path

from build_depfile import write_depfile


def publish_if_changed(path: Path, content: str) -> None:
    data = content.encode("ascii")
    if path.is_file() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_bytes(data)
    temporary.replace(path)


def generate(workspace: Path, inputs: Path, output: Path, header: Path, depfile: Path) -> None:
    version, abi, *paths = inputs.read_text(encoding="utf-8").splitlines()
    files = [Path(path) for path in paths]
    contract = hashlib.sha256(f"{version}\n{abi}\n".encode())
    for path in files:
        relative = path.relative_to(workspace).as_posix()
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        contract.update(f"{relative}:{digest}\n".encode())
    value = contract.hexdigest()
    write_depfile(depfile, output, files)
    publish_if_changed(header, f'#pragma once\n#define DURIN_COOK_COMPATIBILITY "{value}"\n')
    publish_if_changed(output, value + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for name in ("workspace", "inputs", "output", "header", "depfile"):
        parser.add_argument("--" + name, type=Path, required=True)
    generate(**vars(parser.parse_args()))
