"""Integration coverage for DocTool's Git-backed document discovery."""

import subprocess

from DocTool import changes, validation


def test_document_discovery_respects_git_scope_and_repository_ownership(tmp_path, monkeypatch):
    # Isolate both the ownership check and ignore rules from the user's Git settings.
    config = tmp_path / "empty.gitconfig"
    config.touch()
    monkeypatch.setenv("GIT_CONFIG_NOSYSTEM", "1")
    monkeypatch.setenv("GIT_CONFIG_GLOBAL", str(config))
    monkeypatch.setenv("GIT_CONFIG_COUNT", "0")
    monkeypatch.delenv("GIT_CONFIG_PARAMETERS", raising=False)

    repository = (tmp_path / "repository with spaces").resolve()
    repository.mkdir()
    git = ["git", "-c", f"safe.directory={repository.as_posix()}", "-C", str(repository)]
    subprocess.run([*git, "init", "-q"], check=True)
    docs = repository / "Documentation"
    staged = docs / "\u6587\u6863 Example.md"
    nested = docs / "Development/New/Topic.md"
    nested.parent.mkdir(parents=True)
    readme = repository / "README.md"
    for path in (staged, nested, readme, docs / "Ignored.md", docs / "Notes.txt"):
        path.write_text("# Example\n", encoding="utf-8")
    (repository / ".gitignore").write_text("Documentation/Ignored.md\n", encoding="utf-8")
    subprocess.run([*git, "add", staged.relative_to(repository).as_posix()], check=True)

    monkeypatch.setenv("GIT_TEST_ASSUME_DIFFERENT_OWNER", "1")
    untrusted = subprocess.run(
        ["git", "-C", str(repository), "status", "--porcelain"], capture_output=True,
    )
    assert untrusted.returncode != 0
    assert b"safe.directory" in untrusted.stderr
    assert validation._changed_document_paths(repository) == {
        staged.relative_to(repository), nested.relative_to(repository),
    }
    assert changes.repository_markdown_files(repository) == sorted([staged, nested, readme])
