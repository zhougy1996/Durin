"""Internal build tool command line. Reserve stdout for command results."""
import argparse
import json
from pathlib import Path
import sys


def _info(args: argparse.Namespace) -> int:
    print(json.dumps({
        "tool": "DurinBuildTool",
        "packageDir": str(Path(__file__).resolve().parent),
        "python": sys.executable,
        "pythonVersion": sys.version.split()[0],
    }))
    return 0


def _workspace_projects(args: argparse.Namespace) -> int:
    from durin_build.workspace import load_workspace_manifest

    projects = load_workspace_manifest(args.root)
    # Workspace validation excludes CMake list separators from project paths.
    paths = ";".join(project.path.as_posix() for project in projects)
    sys.stdout.buffer.write(paths.encode("utf-8"))
    return 0


def _native_test_registry(args: argparse.Namespace) -> int:
    from .native_test_registry import publish

    publish(args.records, args.output, args.source_dir, args.binary_dir, args.preset)
    return 0


def _game_receipt_inputs(args: argparse.Namespace) -> int:
    from .game_receipt_inputs import assemble

    sys.stdout.buffer.write(assemble(args.graph).encode("utf-8"))
    return 0


def _cook_compatibility(args: argparse.Namespace) -> int:
    from .cook_compatibility import generate

    generate(args.workspace, args.inputs, args.output, args.header, args.depfile)
    return 0


def _target_receipt(args: argparse.Namespace) -> int:
    from .target_receipt import publish

    publish(args.inputs, args.workspace, args.artifacts, args.project, args.catalog, args.output, args.depfile)
    return 0


def _export_backend(args: argparse.Namespace) -> int:
    from .export_component import generate_backend

    generate_backend(args.engine.resolve(), args.runtime.resolve(), args.cmake.resolve(), args.output.resolve())
    return 0


def _emit_cmake_plan(template: Path, content: str, dependencies: list[str]) -> int:
    if not template.exists() or template.read_text(encoding="utf-8") != content:
        template.write_text(content, encoding="utf-8", newline="\n")
    sys.stdout.buffer.write(";".join(dependencies).encode("utf-8"))
    return 0


def _export_component_inputs(args: argparse.Namespace) -> int:
    from .export_component_inputs import plan

    return _emit_cmake_plan(args.output, *plan(args.platform, args.cmake, args.graph))


def _plugin_inventory_inputs(args: argparse.Namespace) -> int:
    from .plugin_inventory_inputs import plan

    return _emit_cmake_plan(args.output, *plan(args.graph))


def _plugin_inventory(args: argparse.Namespace) -> int:
    from .plugin_inventory import publish

    publish(args.catalog, args.inputs, args.output, args.depfile)
    return 0


def _export_component(args: argparse.Namespace) -> int:
    from .export_component import publish

    compatibility = args.compatibility_file.read_text(encoding="ascii").strip()
    publish(args.recipe, args.runtime, args.engine, compatibility, args.abi, args.backend, args.platform)
    return 0


def _bundle_export_component(args: argparse.Namespace) -> int:
    from .export_component import bundle

    bundle(args.component.resolve(), args.project.resolve(), args.receipt.resolve(), args.output.resolve(),
           args.cook.resolve() if args.cook else None)
    return 0


def _required_paths(parser: argparse.ArgumentParser, *names: str) -> None:
    for name in names:
        parser.add_argument(f"--{name}", type=Path, required=True)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="DurinBuildTool", description="Durin engine build tools")
    commands = parser.add_subparsers(dest="command", required=True)
    info = commands.add_parser("info", help="report the active package and Python interpreter as JSON")
    info.set_defaults(handler=_info)
    workspace = commands.add_parser("workspace-projects", help="emit ordered project paths as a UTF-8 CMake list")
    workspace.add_argument("--root", type=Path, required=True, help="directory containing Durin.dworkspace")
    workspace.set_defaults(handler=_workspace_projects)
    registry = commands.add_parser("native-test-registry", help="validate native tests and publish the DevTool registry")
    registry.add_argument("--records", type=Path, required=True, help="CMake declaration TSV")
    registry.add_argument("--output", type=Path, required=True, help="registry JSON destination")
    registry.add_argument("--source-dir", required=True)
    registry.add_argument("--binary-dir", required=True)
    registry.add_argument("--preset", default="", help="defaults to the binary directory name")
    registry.set_defaults(handler=_native_test_registry)
    plan = commands.add_parser("game-receipt-inputs", help="emit the Game receipt specification for CMake")
    plan.add_argument("--graph", type=Path, required=True, help="configured target facts in TSV format")
    plan.set_defaults(handler=_game_receipt_inputs)
    receipt = commands.add_parser("target-receipt", help="publish a completed Game target receipt")
    _required_paths(receipt, "inputs", "workspace", "artifacts", "project", "catalog", "output")
    receipt.add_argument("--depfile", type=Path)
    receipt.set_defaults(handler=_target_receipt)
    cook = commands.add_parser("cook-compatibility", help="generate the shared Editor and Game Cook digest and header")
    _required_paths(cook, "workspace", "inputs", "output", "header", "depfile")
    cook.set_defaults(handler=_cook_compatibility)
    backend = commands.add_parser("export-backend", help="generate the source export backend from Game presets")
    _required_paths(backend, "engine", "runtime", "cmake", "output")
    backend.set_defaults(handler=_export_backend)
    inputs = commands.add_parser("export-component-inputs", help="write the export recipe and emit CMake dependencies")
    _required_paths(inputs, "graph", "output")
    inputs.add_argument("--platform", required=True, choices=("Win64", "MacOS"))
    inputs.add_argument("--cmake", required=True)
    inputs.set_defaults(handler=_export_component_inputs)
    component = commands.add_parser("export-component", help="publish the Editor export component")
    _required_paths(component, "recipe", "runtime", "engine", "compatibility-file", "backend")
    component.add_argument("--abi", required=True)
    component.add_argument("--platform", required=True, choices=("Win64", "MacOS"))
    component.set_defaults(handler=_export_component)
    bundle = commands.add_parser("bundle-export-component", help="package a prebuilt export component")
    _required_paths(bundle, "component", "project", "receipt", "output")
    bundle.add_argument("--cook", type=Path)
    bundle.set_defaults(handler=_bundle_export_component)
    plugin_plan = commands.add_parser("plugin-inventory-inputs", help="write the plugin inventory template and emit native targets")
    _required_paths(plugin_plan, "graph", "output")
    plugin_plan.set_defaults(handler=_plugin_inventory_inputs)
    inventory = commands.add_parser("plugin-inventory", help="stage native plugin files and publish PluginBuild.json")
    _required_paths(inventory, "catalog", "inputs", "output")
    inventory.add_argument("--depfile", type=Path)
    inventory.set_defaults(handler=_plugin_inventory)
    args = parser.parse_args(argv)
    try:
        return args.handler(args)
    except (OSError, ValueError) as exc:
        print(f"DurinBuildTool: {exc}", file=sys.stderr)
        return 1
