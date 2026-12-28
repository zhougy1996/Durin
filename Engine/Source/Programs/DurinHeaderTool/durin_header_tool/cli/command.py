import argparse
from contextlib import ExitStack
from pathlib import Path


def add_common_arguments(parser: argparse.ArgumentParser, *, require_project_files: bool = False):
    parser.add_argument("--discovery", type=Path, help="Reflection manifest for this CMake tree.")
    parser.add_argument("-a","--arch", help="The target architecture (e.g., Win64, Linux, MacOS).", default="Win64", choices=["Win64", "Linux", "MacOS"])
    parser.add_argument("--runtime-variant", help="The workspace runtime variant.", default="DurinEditor")
    parser.add_argument(
        "--tool-fingerprint",
        help="Full tool identity for the configured workspace and default cache identity.",
    )
    parser.add_argument(
        "--cache-fingerprint",
        help="Implementation identity for discovery, export and reflection caches.",
    )
    parser.add_argument("-l", "--log", help="Set the logging level (DEBUG, INFO, WARNING, ERROR, CRITICAL).", default="INFO", required=False, choices=["DEBUG", "INFO", "WARNING", "ERROR", "CRITICAL"])
    parser.add_argument(
        "-q",
        "--quiet",
        action="store_true",
        help="Suppress informational output while preserving warnings and errors.",
    )
    parser.add_argument("--project-file", action="append", default=[], type=Path,
                        required=require_project_files,
                        help="A .dproject file that supplies module ownership and dependency context. May be repeated.")


def _project_output_lock_paths(project):
    from durin_header_tool import config as configs, io as utils

    # Include disabled ordinary modules because preparation can remove their outputs.
    modules = set(project.module_dirs) | {
        module.module_name for module in configs.module_config.MODULE_CONFIGS.values()
        if module.owning_project == project.name and module.owning_plugin
    }
    return [
        utils.get_dht_project_lock_file_path(project.name),
        *(utils.get_dht_module_lock_file_path(name) for name in sorted(modules)),
    ]


def _prepare_projects(project_files, operation, manifest):
    from durin_header_tool.discovery import discover, enabled_modules
    from durin_header_tool.generators.project_cmake_file_generator import generate_project_cmake_file
    from durin_header_tool.generators.module_cmake_file_generator import generate_all_module_cmake_files_for_project
    from durin_header_tool import config as configs, io as utils

    enabled = enabled_modules()
    discover(enabled, manifest)
    projects = {project.path: project for project in configs.project_config.WORKSPACE.projects}
    for path in dict.fromkeys(path.resolve() for path in project_files):
        project = projects[path]
        with ExitStack() as locks:
            for lock_path in _project_output_lock_paths(project):
                locks.enter_context(utils.acquire_output_lock(lock_path, operation))
            generate_project_cmake_file(project.name)
            generate_all_module_cmake_files_for_project(project.name)

    if manifest:
        from durin_header_tool.config.generation_context import save_generation_context
        save_generation_context(manifest, enabled)


def check_discovery(args):
    from durin_header_tool.discovery import check_manifest

    if not args.discovery:
        raise ValueError("check_discovery requires --discovery")
    check_manifest(args.discovery, args.project_file)


def prepare_project_build(args):
    _prepare_projects([args.project], args.function, args.discovery)


def prepare_workspace_build(args):
    _prepare_projects(args.project_file, args.function, args.discovery)


def generate_module_export_file(args):
    from durin_header_tool.generators.module_export_file_generator import generate_module_export_file as generate

    generate(args.module)


def generate_reflection_files(args):
    from durin_header_tool.generators.module_reflection_files_generator import generate_reflection_files as generate

    generate(args.module)


def setup_parser(parser: argparse.ArgumentParser):
    subparsers = parser.add_subparsers(dest="function", required=True)

    check = subparsers.add_parser("check_discovery", help="Refresh Ninja reflection membership dependencies.")
    add_common_arguments(check)
    check.set_defaults(execute=check_discovery)

    prepare_project_parser = subparsers.add_parser(
        "prepare_project_build",
        help="Prepare the build environment for the entire project.",
    )
    prepare_project_parser.add_argument(
        "-p",
        "--project",
        type=Path,
        help="The full path to the .dproject file to prepare.",
        required=True,
    )
    add_common_arguments(prepare_project_parser)
    prepare_project_parser.set_defaults(execute=prepare_project_build)

    prepare_workspace_parser = subparsers.add_parser(
        "prepare_workspace_build",
        help="Prepare build metadata for the supplied workspace projects in order.",
    )
    add_common_arguments(prepare_workspace_parser, require_project_files=True)
    prepare_workspace_parser.set_defaults(execute=prepare_workspace_build)

    module_export_parser = subparsers.add_parser(
        "generate_module_export_file",
        help="Generate the module export file containing export information extracted from the module's headers.",
    )
    module_export_parser.add_argument(
        "-m",
        "--module",
        help="The name of the module to generate export file for.",
        required=True,
    )
    module_export_parser.set_defaults(execute=generate_module_export_file)

    reflection_parser = subparsers.add_parser(
        "generate_reflection_files",
        help="Run the header tool to generate necessary files for the reflection system.",
    )
    reflection_parser.add_argument(
        "-m",
        "--module",
        help="The name of the module to run the header tool for.",
        required=True,
    )
    for generator in (module_export_parser, reflection_parser):
        generator.add_argument("--dep-target", type=Path, help="Stamp to track reflected header dependencies for.")
        add_common_arguments(generator)
    reflection_parser.set_defaults(execute=generate_reflection_files)
