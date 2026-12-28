import argparse
from pathlib import Path

from . import emit_cmake_plan, required_paths


def register(commands) -> None:
    plugin_plan = commands.add_parser("plugin-inventory-inputs", help="write the plugin inventory template and emit native targets")
    required_paths(plugin_plan, "graph", "output")
    plugin_plan.set_defaults(handler=_plugin_inventory_inputs)

    inventory = commands.add_parser("plugin-inventory", help="stage native plugin files and publish PluginBuild.json")
    required_paths(inventory, "catalog", "inputs", "output")
    inventory.add_argument("--depfile", type=Path)
    inventory.set_defaults(handler=_plugin_inventory)


def _plugin_inventory_inputs(args: argparse.Namespace) -> int:
    from ..plugin_inventory_inputs import plan

    return emit_cmake_plan(args.output, *plan(args.graph))


def _plugin_inventory(args: argparse.Namespace) -> int:
    from ..plugin_inventory import publish

    publish(args.catalog, args.inputs, args.output, args.depfile)
    return 0
