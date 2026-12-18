import pytest
import json
import io
import shutil
import subprocess
import sys
from dataclasses import replace
from pathlib import Path
from unittest import mock
from DocTool import __main__ as cli
from DocTool import DocToolError
from DocTool import archive as archive_module
from DocTool import changes as changes_module
from DocTool import handler
from DocTool.archive import apply_lifecycle_archive, preview_lifecycle_archive
from DocTool.model import DocumentKind, ValidationScope
from DocTool.lifecycle import (
    PLAN_LIFECYCLE, ROADMAP_LIFECYCLE, PlanStatus, load_catalog, parse_plan, render_plan_context,
)
from DocTool.rendering import render_listing
from DocTool import validation
from DocTool.catalog import document_references, list_documents, load_document_catalog
PLAN_TEMPLATE = '# {title} Plan\n\nSummary: {summary}\n\nLast reviewed: 2026-07-27\n\nStatus: {status}\nCompleted:{completed}\n\n## Current Status\n'


def test_standalone_doc_tool_runs_without_devtool(tmp_path):
    tools = Path(__file__).resolve().parents[2]
    for package in ('DocTool', 'durin_cli'):
        shutil.copytree(tools / package, tmp_path / 'Tools' / package,
                        ignore=shutil.ignore_patterns('__pycache__'))
    plans = tmp_path / 'Documentation' / 'Plans'
    plans.mkdir(parents=True)
    (plans / 'Example.md').write_text(PLAN_TEMPLATE.format(
        title='Example', summary='Standalone CLI.', status='Active', completed='',
    ), encoding='utf-8')
    command = [sys.executable, '-I', '-S', str(tmp_path / 'Tools' / 'DocTool')]
    args = ['plan', '--query', 'Example']
    result = subprocess.run([*command, *args], capture_output=True, encoding='utf-8')
    assert result.returncode == 0, result.stderr
    assert 'Example' in result.stdout
    launcher = "DocTool.bat" if sys.platform == "win32" else "DocTool"
    shutil.copy2(tools.parent / launcher, tmp_path / launcher)
    launched = subprocess.run([str(tmp_path / launcher), *args], cwd=tools,
                              capture_output=True, encoding="utf-8")
    assert launched.returncode == 0, launched.stderr
    assert launched.stdout == result.stdout
    failure = subprocess.run([*command, 'plan', '--scope', 'archive'],
                             capture_output=True, encoding='utf-8')
    assert failure.returncode == 1
    assert 'archive listings require' in failure.stderr
    assert 'Traceback' not in failure.stderr


def test_dotted_stage_context_preserves_identifiers_and_task_boundaries(tmp_path):
    path = tmp_path / 'Dotted.md'
    path.write_text(PLAN_TEMPLATE.format(title='Dotted', summary='Stage selection.', status='Active', completed='')
                    + '\n## Implementation Stages\n\n'
                    + '### Stage 1: Complete\n\n- [x] Done.\n\n'
                    + '### Stage 1.1: Project ownership\n\n- [ ] Migrate.\n\n'
                    + '### Stage 1.10: Follow-up\n\n- [ ] Later.\n\n'
                    + '### Stage 2: Build\n\n- [ ] Build.\n', encoding='utf-8')
    plan, errors = parse_plan(path)
    assert not errors
    assert plan is not None
    result = json.loads(render_plan_context(plan, repository_root=tmp_path, output_format='json'))
    assert 'stages' not in result
    assert result['selectedStage'] == {
        'number': '1.1', 'title': 'Project ownership',
        'content': '### Stage 1.1: Project ownership\n\n- [ ] Migrate.',
    }
    markdown = render_plan_context(plan, repository_root=tmp_path, output_format='markdown')
    assert 'Stage 1.10: Follow-up' not in markdown
    assert 'Stage 1: Complete' not in markdown
    assert '## Stage Progress' not in markdown

ROADMAP_TEMPLATE = '# {title} Roadmap\n\nSummary: {summary}\n\nLast reviewed: 2026-07-27\n\nStatus: {status}\nCompleted:{completed}\n\n## Current Status\n'


@pytest.mark.parametrize('operation', ['changed', 'markdown'])
def test_document_discovery_accepts_repository_with_different_owner(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    operation: str,
) -> None:
    repository = tmp_path / 'repository with spaces'
    subprocess.run(['git', 'init', '-q', str(repository)], check=True)
    documentation = repository / 'Documentation'
    documentation.mkdir()
    document = documentation / '\u6587\u6863 Example.md'
    document.write_text('# Example\n', encoding='utf-8')
    subprocess.run(
        ['git', '-c', f'safe.directory={repository.resolve().as_posix()}',
         '-C', str(repository), 'add', document.relative_to(repository).as_posix()],
        check=True,
    )

    # Clear inherited trust so the fixture exercises Git's ownership check.
    git_config = tmp_path / 'empty.gitconfig'
    git_config.write_text('', encoding='utf-8')
    monkeypatch.setenv('GIT_CONFIG_NOSYSTEM', '1')
    monkeypatch.setenv('GIT_CONFIG_GLOBAL', str(git_config))
    monkeypatch.setenv('GIT_CONFIG_COUNT', '0')
    monkeypatch.delenv('GIT_CONFIG_PARAMETERS', raising=False)
    monkeypatch.setenv('GIT_TEST_ASSUME_DIFFERENT_OWNER', '1')
    untrusted = subprocess.run(
        ['git', '-C', str(repository), 'status', '--porcelain'],
        capture_output=True,
        check=False,
    )
    assert untrusted.returncode != 0
    assert b'safe.directory' in untrusted.stderr

    if operation == 'changed':
        paths = {
            (repository / path).resolve()
            for path in validation._changed_document_paths(repository)
        }
    else:
        paths = set(changes_module.repository_markdown_files(repository))
    assert paths == {document.resolve()}


@pytest.mark.parametrize("status", ["R ", " C"])
def test_changed_paths_consume_both_git_names(tmp_path, status):
    records = f"{status} Documentation/New Name.md\0Documentation/Old.md\0?? Documentation/Next.md\0 M Notes.txt\0"
    with mock.patch("DocTool.git.subprocess.run", return_value=subprocess.CompletedProcess(
        ["git"], 0, stdout=records.encode(),
    )):
        assert validation._changed_document_paths(tmp_path) == {
            Path("Documentation/New Name.md"), Path("Documentation/Old.md"), Path("Documentation/Next.md"),
        }


@pytest.mark.parametrize("discover, message", [
    (validation._changed_document_paths, "could not discover changed documents: git status failed"),
    (changes_module.repository_markdown_files, "could not discover repository Markdown files: git ls-files failed"),
])
def test_git_discovery_reports_command_when_stderr_is_empty(tmp_path, discover, message):
    with mock.patch("DocTool.git.subprocess.run", return_value=subprocess.CompletedProcess(
        ["git"], 1, stderr=b"",
    )):
        with pytest.raises(DocToolError, match=message):
            discover(tmp_path)


class TestPlanCatalog:

    def test_legacy_plan_defaults_to_active(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        temporary = tmp_path_factory.mktemp('case')
        path = Path(temporary) / 'Legacy.md'
        path.write_text('# Legacy Plan\n\nSummary: Legacy plan.\n\nLast reviewed: 2026-07-27\n\n## Current Status\n', encoding='utf-8')
        plan, errors = parse_plan(path)
        assert errors == []
        assert plan is not None
        assert plan.status == PlanStatus.ACTIVE

    def test_catalog_rejects_duplicate_title_across_active_and_archive(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        temporary = tmp_path_factory.mktemp('case')
        plans = Path(temporary) / 'Plans'
        archive = plans / 'Archive' / '2026-07'
        archive.mkdir(parents=True)
        (plans / 'Current.md').write_text(PLAN_TEMPLATE.format(title='Shared', summary='Current.', status='Active', completed=''), encoding='utf-8')
        (archive / 'Old.md').write_text(PLAN_TEMPLATE.format(title='Shared', summary='Old.', status='Archived', completed=' 2026-07-01'), encoding='utf-8')
        catalog = load_catalog(plans)
        assert any(('duplicate title' in error for error in catalog.errors))


class TestRoadmapCatalog:

    def test_catalog_excludes_readme_and_tracks_lifecycle(self, tmp_path: Path) -> None:
        roadmaps = tmp_path / 'Documentation' / 'Roadmaps'
        roadmaps.mkdir(parents=True)
        (roadmaps / 'README.md').write_text('# Engineering Roadmaps\n', encoding='utf-8')
        path = roadmaps / 'Feature.md'
        path.write_text(
            ROADMAP_TEMPLATE.format(
                title='Feature',
                summary='Coordinate feature plans.',
                status='Completed',
                completed=' 2026-07-20',
            ),
            encoding='utf-8',
        )
        catalog = load_catalog(roadmaps, config=ROADMAP_LIFECYCLE)
        assert catalog.errors == ()
        assert [item.title for item in catalog.completed] == ['Feature']

class TestArchive:

    @pytest.fixture(autouse=True)
    def _setup_repository(self, tmp_path: Path) -> None:
        self.repository = tmp_path
        self.plans = self.repository / 'Documentation' / 'Plans'
        self.plans.mkdir(parents=True)
        subprocess.run(['git', 'init', '-q', str(self.repository)], check=True)
        self.plan = self.plans / 'Feature.md'
        self.plan.write_text(PLAN_TEMPLATE.format(title='Feature', summary='Completed feature.', status='Completed', completed=' 2026-07-20'), encoding='utf-8')
        self.reference = self.repository / 'README.md'
        self.reference.write_text('[Feature](Documentation/Plans/Feature.md)\n', encoding='utf-8')

    def test_json_archive_preview_and_apply(self):
        for dry_run in (True, False):
            args = ["plan", "archive", "2026-07", "--format", "json"]
            if dry_run:
                args.append("--dry-run")
            stdout = io.StringIO()
            assert cli.run(args, repository_root=self.repository, stdout=stdout, stderr=io.StringIO()) == 0
            result = json.loads(stdout.getvalue())
            assert result["applied"] == (not dry_run)
            assert result["referenceFiles"] == ["README.md"]
            assert result["moves"] == [{
                "source": "Documentation/Plans/Feature.md",
                "destination": "Documentation/Plans/Archive/2026-07/Feature.md",
            }]
            assert self.plan.exists() == dry_run

    def test_preview_does_not_modify_files(self) -> None:
        preview = preview_lifecycle_archive(self.plans, '2026-07', PLAN_LIFECYCLE)
        assert len(preview.moves) == 1
        assert self.plan.exists()
        assert self.reference.resolve() in preview.reference_files

    def test_apply_moves_plan_updates_links_and_validates(self) -> None:
        apply_lifecycle_archive(self.plans, '2026-07', PLAN_LIFECYCLE)
        archived = self.plans / 'Archive' / '2026-07' / 'Feature.md'
        assert not self.plan.exists()
        assert 'Status: Archived' in archived.read_text(encoding='utf-8')
        assert self.reference.read_text(encoding='utf-8') == '[Feature](Documentation/Plans/Archive/2026-07/Feature.md)\n'
        assert load_catalog(self.plans).errors == ()

    def test_batch_archive_scans_once_and_lists_only_in_place_references(self):
        second = self.plans / "Second.md"
        second.write_text(PLAN_TEMPLATE.format(
            title="Second", summary="Related feature.", status="Completed",
            completed=" 2026-07-21",
        ) + "\n[Feature](Feature.md)\n", encoding="utf-8")
        with mock.patch.object(
            changes_module, "repository_markdown_files",
            wraps=changes_module.repository_markdown_files,
        ) as scan:
            preview = apply_lifecycle_archive(self.plans, "2026-07", PLAN_LIFECYCLE)
        scan.assert_called_once_with(self.repository.resolve())
        assert {move.source for move in preview.moves} == {self.plan, second}
        assert preview.reference_files == (self.reference,)
        for move in preview.moves:
            assert "Status: Archived" in move.destination.read_text(encoding="utf-8")
        archived = self.plans / "Archive" / "2026-07" / second.name
        assert "[Feature](Feature.md)" in archived.read_text(encoding="utf-8")

    def test_archive_rebases_only_local_destinations(self):
        unchanged = (
            "[Section](#status) [Query](?view=1) [Remote](//host/path)\n"
            "```md\n[Example](../../README.md)\n```\n"
        )
        with self.plan.open("a", encoding="utf-8") as stream:
            stream.write('\n[root]: <../../README.md?view=1#top> "Root"\n' + unchanged)
        apply_lifecycle_archive(self.plans, "2026-07", PLAN_LIFECYCLE)
        archived = self.plans / "Archive" / "2026-07" / "Feature.md"
        assert archived.read_text(encoding="utf-8").endswith(
            '[root]: <../../../../README.md?view=1#top> "Root"\n' + unchanged
        )

    def test_existing_archived_missing_link_does_not_block_apply(self) -> None:
        old_archive = self.plans / 'Archive' / '2026-06'
        old_archive.mkdir(parents=True)
        (old_archive / 'Old.md').write_text(
            PLAN_TEMPLATE.format(
                title='Old',
                summary='Historical plan.',
                status='Archived',
                completed=' 2026-06-20',
            ) + '\n[Removed source](../../../../Source/Removed.cpp)\n',
            encoding='utf-8',
        )

        apply_lifecycle_archive(self.plans, '2026-07', PLAN_LIFECYCLE)

        assert not self.plan.exists()
        assert (
            self.plans / 'Archive' / '2026-07' / 'Feature.md'
        ).exists()

    def test_new_missing_link_in_archived_plan_rolls_back(self) -> None:
        self.plan.write_text(
            self.plan.read_text(encoding='utf-8')
            + '\n[Missing source](../../Source/Missing.cpp)\n',
            encoding='utf-8',
        )

        with pytest.raises(
            archive_module.ArchiveError,
            match='documentation validation regressed after archive',
        ):
            apply_lifecycle_archive(self.plans, '2026-07', PLAN_LIFECYCLE)

        assert self.plan.exists()
        assert not (
            self.plans / 'Archive' / '2026-07' / 'Feature.md'
        ).exists()

    def test_roadmap_archive_updates_links_and_status(self) -> None:
        roadmaps = self.repository / 'Documentation' / 'Roadmaps'
        roadmaps.mkdir()
        roadmap = roadmaps / 'Program.md'
        roadmap.write_text(
            ROADMAP_TEMPLATE.format(
                title='Program',
                summary='Coordinate the program.',
                status='Completed',
                completed=' 2026-07-21',
            ),
            encoding='utf-8',
        )
        reference = self.repository / 'RoadmapReference.md'
        reference.write_text(
            '[Program](Documentation/Roadmaps/Program.md)\n',
            encoding='utf-8',
        )
        preview = preview_lifecycle_archive(roadmaps, '2026-07', ROADMAP_LIFECYCLE)
        assert [move.source for move in preview.moves] == [roadmap.resolve()]
        apply_lifecycle_archive(roadmaps, '2026-07', ROADMAP_LIFECYCLE)
        archived = roadmaps / 'Archive' / '2026-07' / 'Program.md'
        assert 'Status: Archived' in archived.read_text(encoding='utf-8')
        assert reference.read_text(encoding='utf-8') == (
            '[Program](Documentation/Roadmaps/Archive/2026-07/Program.md)\n'
        )
        assert load_catalog(roadmaps, config=ROADMAP_LIFECYCLE).errors == ()

    def test_apply_rejects_stale_inputs_before_writing(self) -> None:
        original_apply = archive_module.apply_change_set

        def edit_then_apply(change_set, *, validator):
            self.reference.write_text(
                '[Feature](Documentation/Plans/Feature.md)\n\nUser edit.\n',
                encoding='utf-8',
            )
            return original_apply(change_set, validator=validator)

        with mock.patch.object(
            archive_module,
            'apply_change_set',
            side_effect=edit_then_apply,
        ):
            with pytest.raises(DocToolError, match='modified after preview'):
                apply_lifecycle_archive(self.plans, '2026-07', PLAN_LIFECYCLE)
        assert self.plan.exists()
        assert self.reference.read_text(encoding='utf-8').endswith('User edit.\n')
        assert not (self.plans / 'Archive' / '2026-07' / 'Feature.md').exists()

class TestDocToolCommands:

    @pytest.fixture(autouse=True)
    def _setup_repository(self, tmp_path: Path) -> None:
        self.repository = tmp_path
        self.plans = self.repository / 'Documentation' / 'Plans'
        self.plans.mkdir(parents=True)
        (self.plans / 'Active.md').write_text(PLAN_TEMPLATE.format(title='Active', summary='Active plan.', status='Active', completed=''), encoding='utf-8')

    def _parse_values(self, arguments: list[str]) -> dict[str, object]:
        namespace = cli.parse(arguments)
        return {key: value for key, value in vars(namespace).items() if key != '_command_spec'}

    @pytest.mark.parametrize("group", [[], ["plan"], ["roadmap"]])
    def test_default_command_is_list(self, group):
        assert self._parse_values(group) == self._parse_values([*group, "list"])
        assert cli.parse(group).output_format == "markdown"

    def test_implicit_plan_list_options_and_group_help(self, capsys):
        namespace = cli.parse(["plan", "--scope", "completed"])
        assert namespace.plan_command == "list"
        assert namespace.scope == "completed"
        with pytest.raises(SystemExit) as result:
            cli.parse(["plan", "--help"])
        assert result.value.code == 0
        assert "manage implementation-plan lifecycle" in capsys.readouterr().out

    @pytest.mark.parametrize("args", [
        ["move", "Documentation/A.md", "Documentation/B.md"],
        ["plan", "archive", "2026-07"],
        ["roadmap", "archive", "2026-07"],
    ])
    def test_mutations_require_explicit_preview(self, args):
        assert cli.parse(args).dry_run is False
        assert cli.parse([*args, "--dry-run"]).dry_run is True
        with pytest.raises(DocToolError):
            cli.parse([*args, "--apply"])

    @pytest.mark.parametrize("args", [
        ["task", "list"], ["task", "remove", "Work.md"],
        ["validate", "--kind", "task"], ["find", "Work", "--kind", "task"],
    ])
    def test_rejects_removed_task_commands_and_kind(self, args):
        with pytest.raises(DocToolError):
            cli.parse(args)

    def test_roadmap_commands_register_separate_lifecycle_requests(self) -> None:
        values = self._parse_values(['roadmap', 'list'])
        assert values['roadmap_command'] == 'list'
        assert 'plan_command' not in values
        archive = self._parse_values(['roadmap', 'archive', '2026-07'])
        assert archive['roadmap_command'] == 'archive'

    def test_lifecycle_listing_uses_the_selected_directory(self):
        roadmaps = self.repository / "Documentation/Roadmaps"
        roadmaps.mkdir()
        (roadmaps / "Future.md").write_text(ROADMAP_TEMPLATE.format(
            title="Future", summary="Roadmap only.", status="Active", completed="",
        ), encoding="utf-8")
        for group, expected, excluded in (
            ("plan", "Active.md", "Future.md"), ("roadmap", "Future.md", "Active.md"),
        ):
            stdout, stderr = io.StringIO(), io.StringIO()
            assert cli.run([group], repository_root=self.repository, stdout=stdout, stderr=stderr) == 0
            assert expected in stdout.getvalue()
            assert excluded not in stdout.getvalue()
            assert not stderr.getvalue()

    @pytest.mark.parametrize("group", ["plan", "roadmap"])
    @pytest.mark.parametrize("scope", ["active", "completed", "archive"])
    def test_lifecycle_listing_reads_only_selected_directories(self, group, scope, markdown_reads):
        directory = self.repository / "Documentation" / (group.title() + "s")
        archive = directory / "Archive/2026-07"
        archive.mkdir(parents=True)
        template = PLAN_TEMPLATE if group == "plan" else ROADMAP_TEMPLATE
        paths = []
        for status in ("Active", "Completed", "Archived"):
            path = (archive if status == "Archived" else directory) / f"{status}.md"
            path.write_text(template.format(
                title=status, summary="Feature.", status=status,
                completed="" if status == "Active" else " 2026-07-01",
            ), encoding="utf-8")
            paths.append(path)
        stdout = io.StringIO()
        query = ["--query", "Archived"] if scope == "archive" else []
        assert cli.run(
            [group, "list", "--scope", scope, *query, "--format", "json"],
            repository_root=self.repository, stdout=stdout, stderr=io.StringIO(),
        ) == 0
        expected = paths[2:] if scope == "archive" else paths[:2]
        assert sorted(markdown_reads) == sorted(expected)
        results = json.loads(stdout.getvalue())[group + "s"]
        assert [item["status"] for item in results] == {
            "active": ["Active"], "completed": ["Completed"], "archive": ["Archived"],
        }[scope]

    def test_context_reads_matching_body_once_and_skips_archive(self, markdown_reads):
        archive = self.plans / "Archive/2026-07"
        archive.mkdir(parents=True)
        (archive / "Old.md").write_text("# Unrelated\n", encoding="utf-8")
        other = self.plans / "Other.md"
        active = self.plans / "Active.md"
        other.write_bytes(PLAN_TEMPLATE.format(
            title="Other", summary="Other.", status="Active", completed="",
        ).encode() + b"x" * 65536 + b"\xff")
        with active.open("a", encoding="utf-8") as stream:
            stream.write("Current progress.\n")
        stdout = io.StringIO()
        assert cli.run(
            ["plan", "context", "active.md"], repository_root=self.repository,
            stdout=stdout, stderr=io.StringIO(),
        ) == 0
        assert "Current progress." in stdout.getvalue()
        assert sorted(markdown_reads) == sorted([active, other])

    def test_lifecycle_listing_errors_use_stderr(self):
        (self.plans / "Broken.md").write_text("# Wrong title\n", encoding="utf-8")
        for command in (["plan"], ["plan", "context", "Active"]):
            stdout, stderr = io.StringIO(), io.StringIO()
            assert cli.run(command, repository_root=self.repository, stdout=stdout, stderr=stderr) == 1
            assert not stdout.getvalue()
            assert "error [doc.plan.invalid]: Documentation/Plans/Broken.md" in stderr.getvalue()

    def test_plan_names_are_case_insensitive_and_accept_slash_aliases(self) -> None:
        expected = self._parse_values(['plan', 'list'])
        assert expected == self._parse_values(['PLAN', 'LIST'])
        assert expected == self._parse_values(['/plan', '/list'])

    @pytest.mark.parametrize("command", [
        ["list"], ["find", "Active"], ["refs", "Documentation/Plans/Active.md"], ["validate"],
        ["move", "Documentation/Topic.md", "Documentation/Moved.md", "--dry-run"],
        ["plan", "list"], ["validate", "--kind", "plan"], ["plan", "context", "Active"],
        ["plan", "archive", "2026-07", "--dry-run"],
        ["roadmap", "list"], ["validate", "--kind", "roadmap"], ["roadmap", "archive", "2026-07", "--dry-run"],
    ])
    def test_command_output_formats(self, command):
        assert cli.parse(command).output_format == "markdown"
        assert cli.parse([*command, "--format", "markdown"]).output_format == "markdown"
        for option in (["--color", "never"], ["--format", "terminal"]):
            with pytest.raises(DocToolError):
                cli.parse([*command, *option])

        docs = self.repository / "Documentation"
        (docs / "Topic.md").write_text("# Topic\n", encoding="utf-8")
        (docs / "Roadmaps").mkdir()
        (docs / "Roadmaps/Future.md").write_text(
            ROADMAP_TEMPLATE.format(title="Future", summary="Future.", status="Active", completed=""),
            encoding="utf-8",
        )
        subprocess.run(["git", "-c", f"safe.directory={self.repository.as_posix()}",
                        "init", "-q", str(self.repository)], check=True)
        stdout, stderr = io.StringIO(), io.StringIO()
        assert cli.run([*command, "--format", "json"], repository_root=self.repository,
                       stdout=stdout, stderr=stderr) == 0
        assert not stderr.getvalue()
        result = json.loads(stdout.getvalue())
        assert result["schemaVersion"] == 1
        if command in (["plan", "list"], ["roadmap", "list"]):
            entry = result[command[0] + "s"][0]
            assert entry["status"] == "Active"
            assert entry["path"].startswith("Documentation/")
            assert entry["completed"] is None

    @pytest.mark.parametrize("kind", ["plan", "roadmap"])
    def test_validation_is_only_a_top_level_command(self, kind):
        with pytest.raises(DocToolError):
            cli.parse([kind, "validate"])

    @pytest.mark.parametrize("options", [
        ["--scope", "active"],
        ["--scope", "archive", "--kind", "reference"],
        ["--scope", "completed", "--kind", "plan", "--include-archive"],
    ])
    def test_rejects_incompatible_validation_filters(self, options):
        with pytest.raises(DocToolError, match="--scope"):
            cli.run(["validate", *options], repository_root=self.repository,
                    stdout=io.StringIO(), stderr=io.StringIO())

    def test_validation_scopes_and_diagnostics(self):
        archive = self.plans / "Archive/2026-07"
        archive.mkdir(parents=True)
        (archive / "Old.md").write_text(PLAN_TEMPLATE.format(
            title="Active", summary="Duplicate.", status="Archived", completed=" 2026-06-01",
        ), encoding="utf-8")
        (self.plans / "Archive/Bad.md").write_text("# Misplaced\n", encoding="utf-8")
        (self.plans / "Done.md").write_text(PLAN_TEMPLATE.format(
            title="Done", summary="Finished.", status="Completed", completed=" 2026-07-01",
        ) + "[Missing](Missing.md)\n", encoding="utf-8")
        for scope, count, codes in (
            ("active", 1, set()),
            ("completed", 1, {"doc.link.missing"}),
            ("archive", 2, {"doc.plan.title_duplicate", "doc.plan.archive_layout", "doc.plan.archive_month"}),
        ):
            output = io.StringIO()
            status = cli.run(["validate", "--kind", "plan", "--scope", scope, "--format", "json"],
                             repository_root=self.repository, stdout=output, stderr=io.StringIO())
            assert status == int(bool(codes))
            result = json.loads(output.getvalue())
            assert result["documents"] == count
            assert {issue["code"] for issue in result["diagnostics"]} == codes
            assert all(issue["path"].startswith("Documentation/Plans/") for issue in result["diagnostics"])

    def test_validation_kind_filter_and_combined_report(self, markdown_reads):
        roadmaps = self.repository / "Documentation/Roadmaps"
        roadmaps.mkdir()
        bad = roadmaps / "Bad.md"
        bad.write_text("# Invalid\n", encoding="utf-8")
        output = io.StringIO()
        assert cli.run(["validate", "--kind", "roadmap"], repository_root=self.repository,
                       stdout=output, stderr=io.StringIO()) == 1
        assert markdown_reads == [bad]
        assert "error [doc.roadmap.invalid]: Documentation/Roadmaps/Bad.md" in output.getvalue()
        output = io.StringIO()
        assert cli.run(["validate", "--kind", "plan", "--kind", "roadmap", "--format", "json"],
                       repository_root=self.repository, stdout=output, stderr=io.StringIO()) == 1
        result = json.loads(output.getvalue())
        assert result["documents"] == 2
        assert result["diagnostics"][0]["path"] == "Documentation/Roadmaps/Bad.md"

    def test_json_validation_failure_and_empty_results(self):
        (self.plans / "Broken.md").write_text("# Invalid\n", encoding="utf-8")
        stdout, stderr = io.StringIO(), io.StringIO()
        assert cli.run(["validate", "--kind", "plan", "--format", "json"], repository_root=self.repository,
                       stdout=stdout, stderr=stderr) == 1
        assert not stderr.getvalue()
        report = json.loads(stdout.getvalue())
        assert report["operation"] == "validate"
        assert report["diagnostics"][0] == {
            "code": "doc.plan.invalid", "severity": "error",
            "path": "Documentation/Plans/Broken.md", "message": "first line must be '# <Feature> Plan'",
        }
        stdout = io.StringIO()
        assert cli.run(["roadmap", "--format", "json"], repository_root=self.repository,
                       stdout=stdout, stderr=stderr) == 0
        assert json.loads(stdout.getvalue())["roadmaps"] == []

    @pytest.mark.parametrize("group", ["plan", "roadmap"])
    def test_archive_list_requires_query_and_rejects_removed_options(self, group, markdown_reads):
        for options in (["--scope", "all"], ["--scope", "archive", "--all-results"]):
            with pytest.raises(DocToolError):
                cli.parse([group, "list", *options])
        for options in ([], ["--query", "   "]):
            with pytest.raises(DocToolError, match="archive listings require --query"):
                cli.run([group, "list", "--scope", "archive", *options],
                        repository_root=self.repository, stdout=io.StringIO(), stderr=io.StringIO())
        assert not markdown_reads

    @pytest.mark.parametrize("command, default, excluded", [
        (["validate"], "all", set()),
        (["plan", "list"], "active", {"changed", "all"}),
        (["roadmap", "list"], "active", {"changed", "all"}),
        (["plan", "context", "Feature"], "active", {"changed"}),
    ])
    def test_scope_choices_and_defaults(self, command, default, excluded):
        assert cli.parse(command).scope == default
        for scope in ValidationScope:
            args = [*command, "--scope", scope.value]
            if scope.value in excluded:
                with pytest.raises(DocToolError):
                    cli.parse(args)
            else:
                assert cli.parse(args).scope == scope.value

    def test_archive_applies_by_default_and_supports_dry_run(self) -> None:
        arguments = ['plan', 'archive', '2026-07', '--dry-run']
        with mock.patch.object(handler, 'preview_lifecycle_archive') as preview:
            preview.return_value = mock.Mock(month='2026-07', moves=())
            result = cli.run(arguments, repository_root=self.repository, stdout=io.StringIO(), stderr=io.StringIO())
        assert result == 0
        preview.assert_called_once_with(self.plans, '2026-07', PLAN_LIFECYCLE)

        arguments = ['plan', 'archive', '2026-07']
        with mock.patch.object(handler, 'apply_lifecycle_archive') as apply:
            apply.return_value = mock.Mock(month='2026-07', moves=())
            result = cli.run(arguments, repository_root=self.repository, stdout=io.StringIO(), stderr=io.StringIO())
        assert result == 0
        apply.assert_called_once_with(self.plans, '2026-07', PLAN_LIFECYCLE)

    def test_plan_context_returns_status_stage_handoff_and_related_code(self) -> None:
        (self.plans / 'Active.md').write_text(
            PLAN_TEMPLATE.format(
                title='Active',
                summary='Active plan.',
                status='Active',
                completed='',
            )
            + '\nImplementation is in progress.\n\n'
            + '## Implementation Stages\n\n'
            + '### Stage 0: Establish the boundary\n\n'
            + '- [x] Complete discovery.\n\n'
            + '#### Acceptance Gate\n\n- Discovery passes.\n\n'
            + '#### Stage 0 Handoff\n\nUse the selected boundary.\n\n'
            + '### Stage 1: Implement the change\n\n'
            + '- [ ] Finish implementation.\n\n'
            + '#### Acceptance Gate\n\n- Implementation passes.\n\n'
            + '## Related Code\n\n- `Source/Feature.cpp`\n',
            encoding='utf-8',
        )
        output = io.StringIO()
        assert cli.run(
            ['plan', 'context', 'Active'],
            repository_root=self.repository,
            stdout=output,
            stderr=io.StringIO(),
        ) == 0
        rendered = output.getvalue()
        assert '## Current Status' in rendered
        assert '### Stage 1: Implement the change' in rendered
        assert '## Stage Progress' not in rendered
        assert 'Complete discovery.' not in rendered
        assert '## Selected Current Stage' in rendered
        assert 'Finish implementation.' in rendered
        assert '## Previous Handoff Context' in rendered
        assert 'Use the selected boundary.' in rendered
        assert '## Related Code' in rendered

    @pytest.mark.parametrize("body, expected", [
        ("", None),
        ("### Stage 0: Done\n- [x] Done.\n### Stage 1.10: Final\n- [X] Done.", "1.10"),
        ("### Stage 0: Done\n~~~md\n- [ ] Example.\n~~~\n### Stage 1: Next\n- [ ] Work.", 1),
    ])
    def test_context_selects_one_stage_or_none(self, body, expected):
        with (self.plans / "Active.md").open("a", encoding="utf-8") as stream:
            stream.write("## Implementation Stages\n" + body + "\n## Related Code\n- [ ] Outside.\n")
        output = io.StringIO()
        assert cli.run(["plan", "context", "Active", "--format", "json"],
                       repository_root=self.repository, stdout=output, stderr=io.StringIO()) == 0
        result = json.loads(output.getvalue())
        assert result["previousHandoff"] is None
        if expected is None:
            assert result["selectedStage"] is None
        else:
            assert result["selectedStage"]["number"] == expected
            assert "Outside." not in result["selectedStage"]["content"]

    @pytest.mark.parametrize("group", ["plan", "roadmap"])
    @pytest.mark.parametrize("month", ["2026-7", "2026-13"])
    def test_archive_rejects_invalid_month_before_discovery(self, group, month, markdown_reads):
        with pytest.raises(archive_module.ArchiveError, match="valid YYYY-MM"):
            cli.run([group, "archive", month, "--dry-run"], repository_root=self.repository,
                    stdout=io.StringIO(), stderr=io.StringIO())
        assert not markdown_reads

    def test_archive_listing_uses_one_table_across_months(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        temporary = tmp_path_factory.mktemp('case')
        plans = Path(temporary) / 'Plans'
        for month, title in (('2026-06', 'Older'), ('2026-07', 'Newer')):
            directory = plans / 'Archive' / month
            directory.mkdir(parents=True)
            (directory / f'{title}.md').write_text(PLAN_TEMPLATE.format(title=title, summary=f'{title} plan.', status='Archived', completed=f' {month}-01'), encoding='utf-8')
        catalog = load_catalog(plans)
        output = render_listing(catalog.archived, plans, scope='archive', output_format='markdown')
        assert output.splitlines() == [
            "| Plan | Primary Scope |",
            "| --- | --- |",
            "| [Newer](Archive/2026-07/Newer.md) | Newer plan. |",
            "| [Older](Archive/2026-06/Older.md) | Older plan. |",
        ]


@pytest.fixture
def markdown_reads(monkeypatch):
    reads = []
    original = Path.open

    def track(path, mode="r", *args, **kwargs):
        if path.suffix == ".md" and "r" in mode:
            reads.append(path)
        return original(path, mode, *args, **kwargs)

    monkeypatch.setattr(Path, "open", track)
    return reads


def test_apply_reuses_verified_bytes_for_rollback(tmp_path, markdown_reads):
    changed = tmp_path / "Index.md"
    moved = tmp_path / "Source.md"
    destination = tmp_path / "Nested" / "Moved.md"
    originals = {changed: b"index\r\n", moved: b""}
    for path, content in originals.items():
        path.write_bytes(content)
    hashes = {path: changes_module.content_hash(data) for path, data in originals.items()}
    changes = changes_module.DocumentChangeSet(
        operation="move",
        changes=(
            changes_module.FileChange(changed, changed, b"updated", hashes[changed]),
            changes_module.FileChange(moved, destination, b"moved", hashes[moved]),
        ),
        preconditions=(),
    )

    def reject():
        assert destination.exists() and not moved.exists()
        raise DocToolError("validation failed")

    with pytest.raises(DocToolError, match="validation failed"):
        changes_module.apply_change_set(changes, validator=reject)
    assert sorted(markdown_reads) == sorted(originals)
    assert {path: path.read_bytes() for path in originals} == originals
    assert not destination.parent.exists()


class TestOrdinaryDocumentation:

    @pytest.fixture(autouse=True)
    def _setup_repository(self, tmp_path: Path) -> None:
        self.repository = tmp_path
        self.documentation = self.repository / 'Documentation'
        runtime = self.documentation / 'Runtime'
        runtime.mkdir(parents=True)
        subprocess.run(['git', 'init', '-q', str(self.repository)], check=True)
        self.index = runtime / 'README.md'
        self.topic = runtime / 'Topic.md'
        self.index.write_text('# Runtime\n\n[Topic](Topic.md)\n', encoding='utf-8')
        self.topic.write_text('# Topic\n\n[Root](README.md)\n', encoding='utf-8')

    @pytest.mark.parametrize("query", [None, "deep keyword"])
    def test_listing_reads_only_candidates_without_resolving_links(self, markdown_reads, query):
        other = self.documentation / "Workspace"
        other.mkdir()
        (other / "Other.md").write_text("# Other\n", encoding="utf-8")
        (self.index.parent / "AGENTS.md").write_text("# Rules\n", encoding="utf-8")
        self.topic.write_text("# Topic\n\n## Details\n[Deep keyword](README.md)\n", encoding="utf-8")
        with mock.patch("DocTool.catalog.document_links", side_effect=AssertionError("link scan")):
            results = list_documents(
                self.repository, under=Path("Documentation/Runtime"), kinds=(DocumentKind.REFERENCE,), query=query,
            )
        assert [doc.title for doc in results] == (["Topic"] if query else ["Runtime", "Topic"])
        assert sorted(markdown_reads) == sorted([self.index, self.topic])
        refs = document_references(self.repository, Path("Documentation/Runtime/Topic.md"))
        assert refs.inbound[0][0].title == "Runtime"

    def test_single_file_and_excluded_roots(self, markdown_reads):
        local = self.documentation / "Local/Secret.md"
        archived = self.documentation / "Plans/Archive/2026-07/Old.md"
        for path in (local, archived):
            path.parent.mkdir(parents=True)
            path.write_text("# Example\n", encoding="utf-8")
            assert not list_documents(self.repository, under=path.relative_to(self.repository))
        assert list_documents(
            self.repository, under=archived.relative_to(self.repository), include_archive=True,
        )[0].title == "Example"
        assert markdown_reads == [archived]

    def test_changed_validation_skips_empty_and_excluded_paths(self, markdown_reads):
        archive = self.documentation / "Roadmaps/Archive/2026-07/Old.md"
        local = self.documentation / "Local/Private.md"
        for path in (archive, local):
            path.parent.mkdir(parents=True)
            path.write_bytes(b"\xff")
        changed = {path.relative_to(self.repository) for path in (archive, local)}
        with mock.patch.object(validation, "_changed_document_paths", side_effect=[set(), changed, changed]):
            for _ in range(2):
                result = validation.validate(self.repository, scope=ValidationScope.CHANGED)
                assert result.document_count == 0
                assert not result.diagnostics
            assert not markdown_reads
            audit = validation.validate(self.repository, scope=ValidationScope.CHANGED, include_archive=True)
        assert markdown_reads == [archive]
        assert [issue.code for issue in audit.diagnostics] == ["doc.read.failed"]

    def test_changed_validation_reads_only_new_nested_files_and_reports_decode_errors(self, markdown_reads):
        # Ignore the fixture documents to isolate an entirely untracked directory.
        (self.repository / ".gitignore").write_text("Documentation/Runtime/\n", encoding="utf-8")
        bad = self.documentation / "Development/New/Invalid.md"
        bad.parent.mkdir(parents=True)
        bad.write_bytes(b"\xff")
        result = validation.validate(self.repository, scope=ValidationScope.CHANGED)
        assert markdown_reads == [bad]
        assert [(d.path, d.code) for d in result.diagnostics] == [
            (bad.relative_to(self.repository), "doc.read.failed")
        ]

    def test_changed_validation_reuses_text_and_ignores_removed_files(self, markdown_reads):
        files = {
            "Plans/Feature.md": PLAN_TEMPLATE.format(title="Feature", summary="Plan.", status="Active", completed=""),
            "Roadmaps/Future.md": ROADMAP_TEMPLATE.format(title="Future", summary="Roadmap.", status="Active", completed=""),
            "Investigations/Issue.md": "# Issue\n\n**Status:** Open\n\n**Last reviewed:** 2026-07-27\n",
        }
        paths = {self.documentation / name for name in files}
        for name, text in files.items():
            path = self.documentation / name
            path.parent.mkdir()
            path.write_text(text, encoding="utf-8")
        changed = {path.relative_to(self.repository) for path in paths}
        changed.add(Path("Documentation/Deleted.md"))
        with mock.patch.object(validation, "_changed_document_paths", return_value=changed):
            result = validation.validate(self.repository, scope=ValidationScope.CHANGED)
        assert result.diagnostics == ()
        assert result.document_count == len(paths)
        assert sorted(markdown_reads) == sorted(paths)

    def test_catalog_classifies_and_filters_documents(self):
        kinds = {
            "Runtime/README.md": "reference",
            "Runtime/Topic.md": "reference",
            "Editor/Guides/Export.md": "reference",
            "Agents/Testing.md": "reference",
            "Roadmaps/README.md": "reference",
            "Investigations/README.md": "reference",
            "Plans/AGENTS.md": "policy",
            "Plans/Work.md": "plan",
            "Roadmaps/Future.md": "roadmap",
            "Investigations/Issue.md": "investigation",
        }
        for name in kinds:
            path = self.documentation / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("# Example\n", encoding="utf-8")

        def listing(*options):
            output = io.StringIO()
            assert cli.run(["list", *options, "--format", "json"], repository_root=self.repository,
                           stdout=output, stderr=io.StringIO()) == 0
            return {doc["path"].removeprefix("Documentation/"): doc["kind"]
                    for doc in json.loads(output.getvalue())["documents"]}

        assert listing() == kinds
        assert listing("--kind", "reference") == {
            path: kind for path, kind in kinds.items() if kind == "reference"
        }
        assert listing("--under", "Documentation/Editor/Guides") == {"Editor/Guides/Export.md": "reference"}

    @pytest.mark.parametrize("kind", ["contract", "router", "guide", "generic"])
    def test_removed_document_kinds_are_rejected(self, kind):
        with pytest.raises(DocToolError):
            cli.parse(["list", "--kind", kind])

    def test_find_matches_natural_language_and_renders_routing_metadata(
        self,
    ) -> None:
        content_browser = self.documentation / 'Runtime' / 'ContentBrowser.md'
        content_browser.write_text(
            '# Content Browser\n\n'
            'Summary: Present assets and coordinate safe deletion.\n\n'
            'Modules: LevelEditor, DurinEd, AssetCore\n\n'
            'Deletion uses an AssetCore transaction.\n',
            encoding='utf-8',
        )
        documents = list_documents(self.repository, query='content browser deletion')
        assert [document.path.as_posix() for document in documents] == [
            'Documentation/Runtime/ContentBrowser.md'
        ]
        assert documents[0].summary == (
            'Present assets and coordinate safe deletion.'
        )
        assert documents[0].modules == (
            'LevelEditor',
            'DurinEd',
            'AssetCore',
        )

        output = io.StringIO()
        assert cli.run(
            ['find', 'content browser deletion'],
            repository_root=self.repository,
            stdout=output,
            stderr=io.StringIO(),
        ) == 0
        rendered = output.getvalue()
        assert 'Present assets and coordinate safe deletion.' in rendered
        assert 'LevelEditor, DurinEd, AssetCore' in rendered

    def test_find_ranks_by_field_then_path(self):
        runtime = self.documentation / "Runtime"
        for name, text in {
            "A.md": "# Source\n\n## Details\nAsset loading.",
            "B.md": "# Asset\n\nSummary: Loading and loading.",
            "C.md": "# Source\n\nModules: AssetCore\nKeywords: loading",
            "D.md": "# Asset Loading",
            "Loading.md": "# Asset",
            "Z.md": "# Loading\n\n## Details\nAsset.",
            "Missing.md": "# Asset",
        }.items():
            (runtime / name).write_text(text, encoding="utf-8")
        results = list_documents(self.repository, query="LOADING asset")
        assert [doc.path.name for doc in results] == [
            "D.md", "Loading.md", "B.md", "C.md", "Z.md", "A.md",
        ]

    @pytest.mark.parametrize("query", ["delete", "deletions", "   ", "---", ""])
    def test_find_rejects_fuzzy_and_empty_matches(self, query):
        self.topic.write_text("# Deletion\n", encoding="utf-8")
        assert list_documents(self.repository, query=query) == ()

    def test_find_limits_ranked_results(self) -> None:
        runtime = self.documentation / 'Runtime'
        for index in range(12):
            (runtime / f'Asset{index}.md').write_text(
                f'# Asset {index}\n\nAsset loading behavior.\n',
                encoding='utf-8',
            )
        output = io.StringIO()
        assert cli.run(
            ['find', 'asset loading', '--format', 'json'],
            repository_root=self.repository,
            stdout=output,
            stderr=io.StringIO(),
        ) == 0
        assert output.getvalue().count('"path"') == 10

    def test_refs_reports_inbound_and_outbound_documents(self) -> None:
        references = document_references(
            self.repository, Path('Documentation/Runtime/Topic.md')
        )
        assert [
            document.path.as_posix() for document, _ in references.inbound
        ] == ['Documentation/Runtime/README.md']
        assert references.outbound[0][0] == Path(
            'Documentation/Runtime/README.md'
        )

    def test_validation_combines_read_title_and_investigation_issues(self, markdown_reads):
        issue = self.documentation / "Investigations/Issue.md"
        issue.parent.mkdir()
        issue.write_text("No title or metadata.\n", encoding="utf-8")
        self.topic.write_bytes(b"\xff")
        result = validation.validate(self.repository)
        assert sorted(markdown_reads) == sorted([issue, self.topic, self.index])
        assert [item.code for item in result.diagnostics] == [
            "doc.title.missing", "doc.read.failed",
            "doc.investigation.status_missing", "doc.investigation.reviewed_missing",
        ]

    def test_validate_reports_structured_missing_link(self) -> None:
        self.topic.write_text('# Topic\n\n[Missing](Missing.md)\n', encoding='utf-8')
        output = io.StringIO()
        result = cli.run(
            ['validate', '--format', 'json'],
            repository_root=self.repository,
            stdout=output,
            stderr=io.StringIO(),
        )
        assert result == 1
        assert '"code": "doc.link.missing"' in output.getvalue()
        assert '"line": 3' in output.getvalue()

    def test_archive_missing_link_is_an_audit_warning(self) -> None:
        archive = self.documentation / 'Plans' / 'Archive' / '2026-07'
        archive.mkdir(parents=True)
        (archive / 'Historical.md').write_text(
            PLAN_TEMPLATE.format(
                title='Historical',
                summary='Historical evidence.',
                status='Archived',
                completed=' 2026-07-20',
            ) + '\n[Removed source](../../../../Source/Removed.cpp)\n',
            encoding='utf-8',
        )
        output = io.StringIO()

        result = cli.run(
            [
                'validate',
                '--include-archive',
                '--format',
                'json',
            ],
            repository_root=self.repository,
            stdout=output,
            stderr=io.StringIO(),
        )

        assert result == 0
        assert '"code": "doc.link.missing"' in output.getvalue()
        assert '"severity": "warning"' in output.getvalue()

    def test_move_and_refs_share_destinations_and_preserve_examples(self):
        source = Path("Documentation/Runtime/Topic.md")
        destination = Path("Documentation/Runtime/New Topic.md")
        examples = (
            "# Runtime\r\n~~~~md\r\n```\r\n~~~\r\n[Example](Topic.md)\r\n"
            "Documentation/Runtime/Topic.md\r\n~~~~\r\n"
            "`[Example](Topic.md)` [External](https://host/Documentation/Runtime/Topic.md)\r\n"
        )
        self.index.write_bytes((examples + (
            '![Image](  %54opic.md?q=1#h "Caption (here)"  )\r\n'
            '[ref]: <Topic.md#part> "Title"\r\n'
            '`Documentation/Runtime/Topic.md` and Documentation\\Runtime\\Topic.md\r\n'
        )).encode())
        assert [line for _, line in document_references(self.repository, source).inbound] == [9, 10]
        changes = changes_module.prepare_move(self.repository, source=source, destination=destination)
        changes_module.apply_move(self.repository, changes)
        assert self.index.read_bytes() == (examples + (
            '![Image](  New%20Topic.md?q=1#h "Caption (here)"  )\r\n'
            '[ref]: <New Topic.md#part> "Title"\r\n'
            '`Documentation/Runtime/New Topic.md` and Documentation\\Runtime\\New Topic.md\r\n'
        )).encode()
        assert [line for _, line in document_references(self.repository, destination).inbound] == [9, 10]

    @pytest.mark.parametrize("invalid", [
        "README.md", "Documentation/../README.md", "Documentation/Runtime/Note.txt",
    ])
    def test_document_paths_are_checked_before_discovery(self, invalid, markdown_reads):
        for args in (["refs", invalid], ["move", "Documentation/Runtime/Topic.md", invalid]):
            with pytest.raises(DocToolError, match="document paths"):
                cli.run(args, repository_root=self.repository, stdout=io.StringIO(), stderr=io.StringIO())
        assert not markdown_reads

    def test_move_rejects_invalid_paths_from_direct_callers(self, markdown_reads):
        source = self.topic.relative_to(self.repository)
        destination = Path("Documentation/Runtime/New.md")
        for path in (
            self.topic, Path("Outside.md"), Path("Documentation/Runtime/../Topic.md"),
            Path("Documentation/Note.txt"), Path("Documentation/Plans/Feature.md"),
            Path("Documentation/AGENTS.md"),
        ):
            with pytest.raises(DocToolError, match="document paths|owning workflow"):
                changes_module.prepare_move(self.repository, source=path, destination=destination)
            with pytest.raises(DocToolError, match="document paths|owning workflow"):
                changes_module.prepare_move(self.repository, source=source, destination=path)
        assert not markdown_reads

    @pytest.mark.parametrize("target, message", [
        ("Outside.md", "outside Documentation"),
        ("Documentation/Plans/Feature.md", "owning workflow"),
    ])
    def test_move_checks_resolved_destination(self, monkeypatch, target, message):
        destination = Path("Documentation/Runtime/Alias.md")
        resolve = Path.resolve

        def resolve_alias(path, *args, **kwargs):
            if path == self.repository / destination:
                return self.repository / target
            return resolve(path, *args, **kwargs)

        monkeypatch.setattr(Path, "resolve", resolve_alias)
        with pytest.raises(DocToolError, match=message):
            changes_module.prepare_move(
                self.repository, source=self.topic.relative_to(self.repository), destination=destination,
            )

    def test_move_rejects_new_reference_in_previously_unchanged_file(self):
        other = self.repository / "README.md"
        other.write_text("# Repository\n", encoding="utf-8")
        changes = changes_module.prepare_move(
            self.repository,
            source=Path("Documentation/Runtime/Topic.md"),
            destination=Path("Documentation/Runtime/New.md"),
        )
        assert changes.reference_files == (self.index,)
        other.write_text("[Topic](Documentation/Runtime/Topic.md)\n", encoding="utf-8")
        with pytest.raises(DocToolError, match="modified after preview"):
            changes_module.apply_move(self.repository, changes)
        assert self.topic.exists()
        assert "[Topic](Topic.md)" in self.index.read_text(encoding="utf-8")

    def test_move_repairs_links_and_is_fingerprint_checked(self) -> None:
        source = Path('Documentation/Runtime/Topic.md')
        destination = Path('Documentation/Runtime/Nested/Topic.md')
        change_set = changes_module.prepare_move(
            self.repository,
            source=source,
            destination=destination,
        )
        assert self.index.read_text(encoding='utf-8') == (
            '# Runtime\n\n[Topic](Topic.md)\n'
        )
        changes_module.apply_move(self.repository, change_set)
        moved = self.documentation / 'Runtime' / 'Nested' / 'Topic.md'
        assert moved.exists()
        assert '[Topic](Nested/Topic.md)' in self.index.read_text(encoding='utf-8')
        assert '[Root](../README.md)' in moved.read_text(encoding='utf-8')

        second = changes_module.prepare_move(
            self.repository,
            source=destination,
            destination=Path(
                'Documentation/Runtime/Nested/Renamed.md'
            ),
        )
        moved.write_text('# User edit\n', encoding='utf-8')
        with pytest.raises(DocToolError, match='modified after preview'):
            changes_module.apply_move(self.repository, second)

    def test_catalog_reflects_external_edits_between_calls(self):
        ref = Path("Documentation/Runtime/Topic.md")
        assert load_document_catalog(self.repository).find(ref).title == "Topic"
        self.topic.write_text("# Updated\n", encoding="utf-8")
        assert load_document_catalog(self.repository).find(ref).title == "Updated"

    def test_apply_validates_written_files_after_previous_catalog_read(self) -> None:
        load_document_catalog(self.repository, include_archive=True)
        destination = Path(
            'Documentation/Runtime/Nested/Topic.md'
        )
        change_set = changes_module.prepare_move(
            self.repository,
            source=Path('Documentation/Runtime/Topic.md'),
            destination=destination,
        )
        invalid_changes = tuple(
            replace(
                change,
                content=b'# Topic\n\n[Missing](Missing.md)\n',
            )
            if change.destination
            == self.repository / destination
            else change
            for change in change_set.changes
        )

        with pytest.raises(DocToolError, match='document validation failed'):
            changes_module.apply_move(
                self.repository,
                replace(change_set, changes=invalid_changes)
            )

        assert self.topic.exists()
        assert not (self.repository / destination).exists()

    def test_move_command_applies_by_default_and_reports_validation(self) -> None:
        output = io.StringIO()
        assert cli.run(
            [
                'move',
                'Documentation/Runtime/Topic.md',
                'Documentation/Runtime/Nested/Topic.md',
            ],
            repository_root=self.repository,
            stdout=output,
            stderr=io.StringIO(),
        ) == 0
        assert not self.topic.exists()
        assert (self.documentation / 'Runtime' / 'Nested' / 'Topic.md').exists()
        assert (
            'Validated all documentation, including archives, plans, and roadmaps.'
            in output.getvalue()
        )
