import io

import pytest

from durin_dev_tool.context import RepositoryContext
from durin_dev_tool.registry import CommandRegistry


def run_asset_tool(arguments, response=None, *, repository=None):
    repository = repository or RepositoryContext.load()
    spec, namespace = CommandRegistry().parse(arguments)
    output = io.StringIO()
    errors = io.StringIO()
    commands = []

    def run(command, **kwargs):
        if response is None:
            pytest.fail("invalid input launched the native tool")
        commands.append(command)
        return response

    result = spec.load_handler()(
        namespace, repository_root=repository.root, repository_context=repository,
        stdout=output, stderr=errors, command_runner=run,
        executable_resolver=lambda *_: repository.root / "DurinAssetTool.exe",
    )
    assert result == 0, errors.getvalue()
    command, = commands
    return command, output.getvalue()
