"""Interactive completion depends only on the command registry."""

import io
from pathlib import Path
from unittest import mock

import pytest

from durin_dev_tool.context import RepositoryContext
from durin_dev_tool.registry import CommandRegistry
from durin_dev_tool.shell import run_shell, shell_completion_candidates, split_windows_command_line


ROOT = Path(__file__).resolve().parents[3]


def complete(line, cursor=None):
    return shell_completion_candidates(CommandRegistry(), line, cursor)


@pytest.mark.parametrize("line", [
    "preset Win", "build --preset=Win", "build --profile win", "build --preset 2",
    "create module Demo --deps Core En", "create module Demo --public-deps=En",
])
def test_completion_never_loads_repository_metadata(line):
    with mock.patch.object(RepositoryContext, "load", side_effect=AssertionError("workspace read")):
        assert complete(line) == ()
        assert complete("worktree pr") == ("prepare",)


@pytest.mark.parametrize("line, expected", [
    ("build --log-mode c", ("compact",)),
    ("help build --", ()),
    ("test --test-jobs ", ()),
    ("CREATE MO", ("module",)),
    ("help doc", ()),
    ("help worktree op", ()),
    ("build --log-mode=co", ("--log-mode=compact",)),
    ("create module Demo --deps Core --kind ed", ("editor",)),
    ("create module Demo --deps Core --public", ("--public-deps",)),
    ('cook --project "Project With Spaces.dproject" --target wi', ("win64",)),
    ('cook --project "unfinished --tar', ()),
    ("run -- --h", ()),
    ("unknown --h", ()),
    ("quit", ("quit",)),
])
def test_registry_completion(line, expected):
    assert complete(line) == expected


@pytest.mark.parametrize('line', ['build --h', 'create --h', 'create module Demo --deps Core --h'])
def test_automatic_help_option_is_offered(line):
    assert complete(line) == ('--help',)


def test_help_paths_and_current_options_exclude_retired_syntax():
    assert complete('help create mo') == ('module',)
    assert complete('doc ') == ()
    assert complete('test exp') == ()
    for line in ('build --target', 'build --plain', 'build --output', 'build --agent',
                 'create module Demo --private-dependency', 'create module Demo --public-dependency',
                 'create module Demo --optional-private-dependency', 'create module Demo --optional-public-dependency',
                 'asset resave --apply', 'test --parallel'):
        assert complete(line) == ()
    assert complete('run -- --preset Win64-Release') == ()


def test_completion_uses_only_input_before_cursor():
    assert complete("build --log-mode co Core", len("build --log-mode co")) == ("compact",)


def test_prompt_toolkit_completion_replaces_only_the_current_prefix():
    from prompt_toolkit.document import Document
    from durin_dev_tool.shell import _interactive_input

    with (mock.patch("durin_dev_tool.shell.sys.stdin.isatty", return_value=True),
          mock.patch("prompt_toolkit.PromptSession") as prompt):
        _interactive_input(CommandRegistry(), mock.Mock(isatty=lambda: True))
    completer = prompt.call_args.kwargs["completer"]
    matches = list(completer.get_completions(Document("build --log-mode=co"), None))
    assert [(item.text, item.start_position) for item in matches] == [
        ("--log-mode=compact", -len("--log-mode=co"))
    ]


def test_readline_completion_uses_the_same_registry():
    import sys
    from durin_dev_tool.shell import _configure_readline_completion

    line = "build --log-mode co"
    readline = mock.Mock(__doc__="readline", get_line_buffer=lambda: line, get_endidx=lambda: len(line))
    with mock.patch.dict(sys.modules, {"readline": readline}):
        _configure_readline_completion(CommandRegistry())
    complete_value = readline.set_completer.call_args.args[0]
    assert complete_value("", 0) == "compact"
    assert complete_value("", 1) is None


def test_windows_quoted_paths_and_empty_arguments():
    assert split_windows_command_line(r'run -- "C:\Game Files\test" ""') == [
        "run", "--", r"C:\Game Files\test", "",
    ]


def test_interactive_errors_and_interrupts_return_to_prompt():
    stdout, stderr = io.StringIO(), io.StringIO()
    read = mock.Mock(side_effect=["", KeyboardInterrupt, 'build "bad', "unknown", "/help worktree", "quit"])
    assert run_shell(registry=CommandRegistry(), repository_root=ROOT, stdout=stdout,
                     stderr=stderr, input_func=read) == 0
    assert "invalid command" in stderr.getvalue()
    assert "unknown" in stderr.getvalue()
    assert "prepare" in stdout.getvalue()
