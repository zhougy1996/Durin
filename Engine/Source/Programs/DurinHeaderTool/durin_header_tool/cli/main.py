import argparse
from contextlib import ExitStack
import logging
from durin_header_tool import config as configs
from durin_header_tool import io as utils
from .command import setup_parser

def init_logging(log_level_str: str, *, quiet: bool = False):
    log_level = (
        logging.WARNING
        if quiet
        else getattr(logging, log_level_str.upper(), logging.INFO)
    )
    logging.basicConfig(level=log_level, format="[%(levelname)s] %(message)s")


def _get_output_lock_paths(args):
    if args.function in {"generate_module_export_file", "generate_reflection_files"}:
        configs.get_module_config(args.module)  # Validate the module before using it as a lock scope.
        return [utils.get_dht_module_lock_file_path(args.module)]
    return []

def main():
    parser = argparse.ArgumentParser(description="Durin Header Tool")
    setup_parser(parser)
    args = parser.parse_args()

    configs.ARCH = args.arch
    configs.RUNTIME_VARIANT = args.runtime_variant
    if args.tool_fingerprint is None:
        from durin_header_tool.model.reflection_info import TOOL_VERSION
        args.tool_fingerprint = TOOL_VERSION
    configs.TOOL_FINGERPRINT = args.tool_fingerprint
    configs.CACHE_FINGERPRINT = args.cache_fingerprint
    init_logging(args.log, quiet=args.quiet)
    if args.function == "check_discovery":
        return args.execute(args)

    generating = args.function in {"generate_module_export_file", "generate_reflection_files"}
    if generating and args.discovery:
        from durin_header_tool.config.generation_context import load_generation_context
        load_generation_context(args.discovery, args.module)
    else:
        project_files = list(args.project_file)
        if args.function == "prepare_project_build":
            project_files.append(args.project)
        configs.init_configs(project_files)
        if generating:
            from durin_header_tool.discovery import discover
            discover(configs.collect_all_dependent_modules(args.module) | {args.module})

    with ExitStack() as lock_stack:
        for lock_path in _get_output_lock_paths(args):
            lock_stack.enter_context(utils.acquire_output_lock(lock_path, args.function))
        args.execute(args)
        if generating and args.dep_target:
            from durin_header_tool.discovery import write_depfile
            module = configs.get_module_config(args.module)
            write_depfile(args.dep_target, ((module.module_dir / h).as_posix() for h in module.reflect_headers))

if __name__ == "__main__":
    main()
