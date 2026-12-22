from collections.abc import Iterable
from pathlib import Path
import sys


def reflected_header_stem(logical_header: str) -> str:
    return Path(logical_header.replace("\\", "/")).stem


def module_generated_source_name(module_name: str) -> str:
    return f"{module_name}.module.gen.cpp"


def header_generated_names(logical_header: str) -> tuple[str, str]:
    stem = reflected_header_stem(logical_header)
    return f"{stem}.gen.h", f"{stem}.gen.cpp"


def output_key(name: str) -> str:
    # Match the default case-insensitive Windows and macOS build volumes.
    return name.casefold() if sys.platform in ("win32", "darwin") else name


def generated_output_names(module_name: str, reflect_headers: Iterable[str]) -> list[str]:
    module_source = module_generated_source_name(module_name)
    owners = {output_key(module_source): module_name}
    outputs = [module_source]
    for header in reflect_headers:
        header_name, source_name = header_generated_names(header)
        for name in (source_name, header_name):
            key = output_key(name)
            if key in owners:
                raise ValueError(f"Generated output {name} conflicts between {owners[key]} and {header}")
            owners[key] = header
            outputs.append(name)
    return outputs


def header_generated_paths(output_dir: Path, logical_header: str) -> tuple[Path, Path]:
    header_name, source_name = header_generated_names(logical_header)
    return output_dir / header_name, output_dir / source_name
