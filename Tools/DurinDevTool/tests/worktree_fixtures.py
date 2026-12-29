import os

from durin_dev_tool.context import CommandIO, RepositoryContext
from durin_dev_tool.worktree import git, links
from durin_dev_tool.worktree.models import Worktree


def main_repository(tmp_path):
    repository = RepositoryContext.load().at_root(tmp_path / "main")
    for relative in repository.config.worktrees.shared_directories:
        (repository.root / relative).mkdir(parents=True, exist_ok=True)
    return repository


def run_git(repository, *arguments):
    result = git.git_command(arguments, repository=repository)
    git.require_git_success(result, "Preparing worktree fixture")


def git_repository(tmp_path):
    repository = main_repository(tmp_path)
    run_git(repository, "init", "-b", "main")
    environment = repository.config.worktrees.python_environment
    (repository.root / ".gitignore").write_text(f"{environment.as_posix()}/\ncache/\n", encoding="utf-8")
    run_git(repository, "add", ".gitignore")
    run_git(
        repository, "-c", "user.name=Worktree Test", "-c", "user.email=worktree@example.invalid",
        "-c", "commit.gpgsign=false", "commit", "-m", "Initialize worktree fixture",
    )
    return repository


def registered_worktrees(tmp_path, monkeypatch, *, locked=False):
    repository = main_repository(tmp_path)
    linked = tmp_path / "feature"
    linked.mkdir()
    trees = [Worktree(repository.root, "main"), Worktree(linked, "feature", locked)]
    monkeypatch.setattr(git, "get_worktrees", lambda *args, **kwargs: trees)
    return repository, linked


def link_directory(source, target):
    links.create_directory_link(
        source, target, link_type="junction" if os.name == "nt" else "symlink",
        dry_run=False, command_io=CommandIO.system(),
    )
