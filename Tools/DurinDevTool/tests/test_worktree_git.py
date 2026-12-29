import io

from durin_dev_tool.context import CommandIO
from durin_dev_tool.registry import CommandRegistry
from durin_dev_tool.worktree import transactions

from .worktree_fixtures import git_repository, run_git


def test_add_prepares_and_lists_new_branch(tmp_path, monkeypatch):
    repository = git_repository(tmp_path)
    target = tmp_path / "feature tree"
    monkeypatch.setattr(transactions, "validate_prerequisites", lambda *args, **kwargs: None)
    registry = CommandRegistry()
    add = registry.parse(["worktree", "add", str(target), "-b", "topic", "--source", str(repository.root)])
    assert registry.execute(*add, repository_context=repository, command_io=CommandIO.system()) == 0
    for relative in repository.config.worktrees.shared_directories:
        assert (target / relative).samefile(repository.root / relative)

    detached = tmp_path / "other"
    run_git(repository, "worktree", "add", "--detach", str(detached))
    run_git(repository, "worktree", "lock", str(detached))
    output = io.StringIO()
    assert registry.execute(*registry.parse(["worktree"]), repository_context=repository, stdout=output) == 0
    lines = output.getvalue().splitlines()
    assert any("topic" in line and str(target) in line for line in lines)
    assert any("detached" in line and "locked" in line and str(detached) in line for line in lines)
