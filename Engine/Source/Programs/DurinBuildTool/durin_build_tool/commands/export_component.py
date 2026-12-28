import argparse
from pathlib import Path

from . import emit_cmake_plan, required_paths


def register(commands) -> None:
    backend = commands.add_parser("export-backend", help="generate the source export backend from Game presets")
    required_paths(backend, "engine", "runtime", "cmake", "output")
    backend.set_defaults(handler=_export_backend)

    inputs = commands.add_parser("export-component-inputs", help="write the export recipe and emit CMake dependencies")
    required_paths(inputs, "graph", "output")
    inputs.add_argument("--platform", required=True, choices=("Win64", "MacOS"))
    inputs.add_argument("--cmake", required=True)
    inputs.set_defaults(handler=_export_component_inputs)

    component = commands.add_parser("export-component", help="publish the Editor export component")
    required_paths(component, "recipe", "runtime", "engine", "compatibility-file", "backend")
    component.add_argument("--abi", required=True)
    component.add_argument("--platform", required=True, choices=("Win64", "MacOS"))
    component.set_defaults(handler=_export_component)

    bundle = commands.add_parser("bundle-export-component", help="package a prebuilt export component")
    required_paths(bundle, "component", "project", "receipt", "output")
    bundle.add_argument("--cook", type=Path)
    bundle.set_defaults(handler=_bundle_export_component)


def _export_backend(args: argparse.Namespace) -> int:
    from ..export_component import generate_backend

    generate_backend(args.engine.resolve(), args.runtime.resolve(), args.cmake.resolve(), args.output.resolve())
    return 0


def _export_component_inputs(args: argparse.Namespace) -> int:
    from ..export_component_inputs import plan

    return emit_cmake_plan(args.output, *plan(args.platform, args.cmake, args.graph))


def _export_component(args: argparse.Namespace) -> int:
    from ..export_component import publish

    compatibility = args.compatibility_file.read_text(encoding="ascii").strip()
    publish(args.recipe, args.runtime, args.engine, compatibility, args.abi, args.backend, args.platform)
    return 0


def _bundle_export_component(args: argparse.Namespace) -> int:
    from ..export_component import bundle

    bundle(args.component.resolve(), args.project.resolve(), args.receipt.resolve(), args.output.resolve(),
           args.cook.resolve() if args.cook else None)
    return 0
