import io
import subprocess
from pathlib import Path
from unittest import mock

import pytest

from durin_dev_tool.context import CommandIO, RepositoryContext
from durin_dev_tool.python_environment import prepared_python_path
from durin_dev_tool.registry import CommandRegistry
from durin_dev_tool.worktree import git, handler, transactions
from durin_dev_tool.worktree.models import WorktreeToolError

from .worktree_fixtures import git_repository, link_directory, registered_worktrees, run_git


@pytest.mark.skipif(not git.is_windows(), reason='Windows Git long-path removal')
@pytest.mark.parametrize('force', [False, True])
def test_remove_long_paths_preserves_shared_junction_target(tmp_path: Path, force: bool) -> None:
    repository = git_repository(tmp_path)
    main = repository.root
    linked = tmp_path / "feature"
    run_git(repository, "worktree", "add", "--detach", str(linked))
    run_git(repository, "config", "core.longpaths", "false")
    environment = repository.config.worktrees.python_environment
    shared = main / environment
    marker = shared / 'preserved.txt'
    marker.write_text('preserved', encoding='utf-8')
    link_directory(shared, linked / environment)
    deep = linked / 'cache'
    while len(str(deep)) < 300:
        deep /= 'nested-build-output'
    deep.mkdir(parents=True)
    (deep / 'artifact.txt').write_text('generated', encoding='utf-8')

    transactions.remove_worktree(
        linked, force=force, dry_run=False, repository=repository, command_io=CommandIO.system(),
    )

    assert not linked.exists()
    assert [worktree.path for worktree in git.get_worktrees(repository)] == [main]
    assert marker.read_text(encoding='utf-8') == 'preserved'
    result = git.git_command(['config', '--local', '--get', 'core.longpaths'], repository=repository)
    assert result.returncode == 0
    assert result.stdout.strip() == 'false'


def test_prepare_current_worktree_restarts_an_interactive_shell(tmp_path):
    repository = RepositoryContext.load().at_root(tmp_path)
    _, namespace = CommandRegistry().parse(["worktree", "prepare"])
    session = {}
    with mock.patch.object(transactions, "prepare_worktree"), mock.patch.object(
        subprocess, "run", return_value=subprocess.CompletedProcess([], 0)
    ) as launch:
        assert handler.run(
            namespace, repository_root=tmp_path, repository_context=repository,
            stdout=io.StringIO(), stderr=io.StringIO(), session_state=session,
        ) == 0
    command = launch.call_args.args[0]
    assert Path(command[0]) == prepared_python_path(tmp_path, repository.config.worktrees.python_environment)
    assert "shell" in command
    assert session["exit_requested"]


def test_remove_refuses_main_worktree(tmp_path, monkeypatch):
    repository, _ = registered_worktrees(tmp_path, monkeypatch)
    with pytest.raises(WorktreeToolError, match="main worktree"):
        transactions.remove_worktree(
            repository.root, force=True, dry_run=False, repository=repository, command_io=CommandIO.system(),
        )


def test_failed_removal_restores_shared_directories(tmp_path, monkeypatch):
    repository, linked = registered_worktrees(tmp_path, monkeypatch)
    paths = repository.config.worktrees
    shared = (paths.python_environment, paths.vscode_directory)
    for relative in shared:
        source = repository.root / relative
        (source / "marker").write_text("preserved")
        link_directory(source, linked / relative)

    def fail_removal(arguments, **kwargs):
        for relative in shared:
            assert not (linked / relative).exists()
        return subprocess.CompletedProcess(arguments, 1, stderr="locked")

    monkeypatch.setattr(git, "git_command", fail_removal)
    with pytest.raises(WorktreeToolError, match="locked"):
        transactions.remove_worktree(
            linked, force=True, dry_run=False, repository=repository, command_io=CommandIO.system(),
        )

    for relative in shared:
        assert (linked / relative).samefile(repository.root / relative)
        assert (linked / relative / "marker").read_text() == "preserved"
