import pytest

from durin_dev_tool.context import CommandIO
from durin_dev_tool.worktree import transactions
from durin_dev_tool.worktree.models import WorktreeToolError

from .worktree_fixtures import link_directory, registered_worktrees


def prepare(repository, linked):
    transactions.prepare_worktree(
        linked, source_value=str(repository.root), link_type="auto", dry_run=False,
        repository=repository, command_io=CommandIO.system(),
    )


def test_prepare_locked_worktree_replaces_stale_link_and_shares_configured_directories(tmp_path, monkeypatch):
    repository, linked = registered_worktrees(tmp_path, monkeypatch, locked=True)
    paths = repository.config.worktrees
    old = tmp_path / "old"
    old.mkdir()
    marker = old / "settings.json"
    marker.write_text("preserved")
    link_directory(old, linked / paths.vscode_directory)
    monkeypatch.setattr(transactions, "validate_prerequisites", lambda *args, **kwargs: None)

    prepare(repository, linked)

    assert marker.read_text() == "preserved"
    for relative in paths.shared_directories:
        assert (linked / relative).samefile(repository.root / relative)


def test_missing_source_leaves_target_empty(tmp_path, monkeypatch):
    repository, linked = registered_worktrees(tmp_path, monkeypatch)
    (repository.root / repository.config.worktrees.external_directory).rmdir()
    with pytest.raises(WorktreeToolError, match="missing"):
        prepare(repository, linked)
    assert not list(linked.iterdir())


def test_prepare_preserves_local_agent_config(tmp_path, monkeypatch):
    repository, linked = registered_worktrees(tmp_path, monkeypatch)
    local = linked / repository.config.worktrees.agent_directory / "DevTool.user.json"
    local.parent.mkdir()
    local.write_text("local settings")
    with pytest.raises(WorktreeToolError, match="already exists"):
        prepare(repository, linked)
    assert local.read_text() == "local settings"
    assert list(linked.iterdir()) == [local.parent]


def test_remove_rejects_unexpected_directory_link_even_with_force(tmp_path, monkeypatch):
    repository, linked = registered_worktrees(tmp_path, monkeypatch)
    unexpected = linked / "unexpected"
    link_directory(repository.root, unexpected)
    with pytest.raises(WorktreeToolError, match="unexpected directory links"):
        transactions.remove_worktree(
            linked, force=True, dry_run=False, repository=repository, command_io=CommandIO.system(),
        )
    assert unexpected.samefile(repository.root)
