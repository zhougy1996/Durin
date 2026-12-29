import json
import shlex
import subprocess
from itertools import groupby
from pathlib import Path

import pytest

import OpenWorktrees as terminal
from durin_dev_tool.context import CommandIO, RepositoryContext
from durin_dev_tool.worktree.models import Worktree, WorktreeToolError


@pytest.fixture
def repository(tmp_path):
    return RepositoryContext.load().at_root(tmp_path)


def test_windows_tabs_use_per_worktree_environments(repository, monkeypatch):
    trees = [Worktree(repository.root / name, name) for name in ("main", "feature tree")]
    for tree in trees:
        config = tree.path / repository.config.paths.local_build_config
        config.parent.mkdir(parents=True)
        script = tree.path / "setup.cmd"
        script.touch()
        config.write_text(json.dumps({
            "version": 1,
            "toolchain": {"environmentScript": str(script), "environmentArguments": ["x64"]},
        }), encoding="utf-8")

    monkeypatch.setattr(terminal.sys, "platform", "win32")
    monkeypatch.setattr(terminal, "get_worktrees", lambda *_: trees)

    tabs = []

    def launch(args, **kwargs):
        assert args[0] == "wt.exe"
        for separator, group in groupby(args, key=lambda arg: arg == ";"):
            if not separator:
                tabs.append(set(group))
        return subprocess.CompletedProcess(args, 0)

    monkeypatch.setattr(terminal.subprocess, "run", launch)
    terminal.open_worktree_terminals(repository, CommandIO.system(), dry_run=False)

    assert len(tabs) == len(trees)
    for tree in trees:
        assert any({str(tree.path), str(tree.path / "setup.cmd"), "x64"} <= tab for tab in tabs)


def test_iterm_quotes_paths_and_reports_automation_failure(repository, monkeypatch):
    path = Path("/repo space/'quoted\"$(touch unwanted)")
    monkeypatch.setattr(terminal.sys, "platform", "darwin")
    monkeypatch.setattr(terminal, "get_worktrees", lambda *_: [Worktree(path, "main")])

    def denied(args, **kwargs):
        assert args[0] == "osascript"
        assert str(path) not in kwargs["input"]
        assert any(shlex.quote(str(path)) in arg and shlex.quote(path.name) in arg for arg in args)
        return subprocess.CompletedProcess(args, 1, stderr="Not authorized (-1743)")

    monkeypatch.setattr(terminal.subprocess, "run", denied)
    with pytest.raises(WorktreeToolError, match="Automation.*-1743"):
        terminal.open_worktree_terminals(repository, CommandIO.system(), dry_run=False)


@pytest.mark.parametrize("line_break", ["\n", "\r"])
def test_iterm_rejects_paths_that_inject_shell_lines(line_break):
    with pytest.raises(WorktreeToolError, match="line breaks"):
        terminal.iterm_arguments([Worktree(Path("/repo" + line_break + "exit"), "main")])


@pytest.mark.parametrize("platform", ["darwin", "win32", "linux"])
def test_preview_and_unsupported_platform_do_not_launch(repository, monkeypatch, platform):
    monkeypatch.setattr(terminal.sys, "platform", platform)
    monkeypatch.setattr(terminal, "get_worktrees", lambda *_: [Worktree(repository.root, "main")])
    monkeypatch.setattr(terminal.subprocess, "run", lambda *a, **kw: pytest.fail("unexpected terminal launch"))
    if platform == "linux":
        with pytest.raises(WorktreeToolError, match="supports"):
            terminal.open_worktree_terminals(repository, CommandIO.system(), dry_run=False)
    else:
        terminal.open_worktree_terminals(repository, CommandIO.system(), dry_run=True)
