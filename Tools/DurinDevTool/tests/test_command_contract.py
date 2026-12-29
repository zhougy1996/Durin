
import io
import re
from datetime import datetime, timezone
from pathlib import Path
from unittest import mock

import pytest

PRODUCT_ROOT = Path(__file__).resolve().parents[1]
REPOSITORY_ROOT = PRODUCT_ROOT.parents[1]
from durin_dev_tool import cli
from durin_dev_tool.context import CommandIO, RepositoryContext
from durin_dev_tool.bootstrap import manifests as bootstrap_manifests
from durin_dev_tool.build.errors import BuildToolError
from durin_dev_tool.errors import DevToolError
from durin_dev_tool.registry import CommandRegistry, CommandSpec
from durin_dev_tool.shell import split_shell_command


def comparable_namespace(namespace: object) -> dict[str, object]:
    return {name: value for name, value in vars(namespace).items() if not name.startswith("_")}


class TestCommandGrammarContract:

    def test_current_documentation_and_help_examples_parse(self) -> None:
        registry = CommandRegistry()
        examples = []
        files = [REPOSITORY_ROOT / 'README.md', *(REPOSITORY_ROOT / 'Documentation').rglob('*.md')]
        for path in files:
            if any(part in {'Archive', 'Plans', 'Roadmaps', 'Investigations', 'Local'} for part in path.parts):
                continue
            fenced = False
            for line_number, line in enumerate(path.read_text(encoding='utf-8').splitlines(), 1):
                if line.strip().startswith('```'):
                    fenced = not fenced
                    continue
                match = re.match(r'^\s*(?:\.\\DevTool\.bat|\./DevTool|DurinDevTool>)\s+(.+)$', line)
                if fenced and match:
                    command = match[1].split(' # ', 1)[0].strip()
                    if line.lstrip().startswith('DurinDevTool>') and command in {'exit', 'quit'}:
                        continue
                    if any(token in command for token in ('<', '...', '[', '`')) or command.endswith('\\'):
                        continue
                    examples.append((f'{path.name}:{line_number}', command))
        def help_examples(spec):
            for line in spec.epilog.splitlines():
                if line.strip().startswith('DevTool '):
                    examples.append((f'help {spec.name}', line.strip()[len('DevTool '):]))
            for child in spec.subcommands:
                help_examples(child)
        for spec in registry.specifications:
            help_examples(spec)
        assert examples
        failures = []
        for location, command in examples:
            try:
                registry.parse(split_shell_command(command))
            except DevToolError as error:
                failures.append(f'{location}: {command}: {error}')
        assert not failures, '\n'.join(failures[:5])

    def test_module_dependency_lists_are_concise_and_preserve_categories(self) -> None:
        from durin_dev_tool.scaffolding.handler import request_from_namespace
        _, namespace = CommandRegistry().parse([
            'create', 'module', 'Gameplay', '--project', 'Sandbox/Sandbox.dproject',
            '--deps', 'Core', 'Engine', '--deps', 'InputCore',
            '--public-deps', 'AssetCore', '--optional-deps', 'DurinEd',
            '--optional-public-deps', 'CoreAssets',
        ])
        request = request_from_namespace(namespace)
        assert request.private_dependencies == ('Core', 'Engine', 'InputCore')
        assert request.public_dependencies == ('AssetCore',)
        assert request.optional_private_dependencies == ('DurinEd',)
        assert request.optional_public_dependencies == ('CoreAssets',)
        for flag in ('--private-dependency', '--public-dependency', '--optional-private-dependency', '--optional-public-dependency'):
            with pytest.raises(DevToolError):
                CommandRegistry().parse(['create', 'module', 'Gameplay', '--project', 'Sandbox/Sandbox.dproject', flag, 'Core'])

    @pytest.mark.parametrize('path', [('test',), ('cook',), ('create', 'module'), ('asset', 'resave')])
    def test_direct_and_command_help_have_the_same_concise_usage(self, path) -> None:
        from contextlib import redirect_stdout
        registry = CommandRegistry()
        stdout = io.StringIO()
        with redirect_stdout(stdout), pytest.raises(SystemExit) as result:
            registry.parse([*path, '--help'])
        assert result.value.code == 0
        assert stdout.getvalue().strip() == registry.format_command_help(path)
        assert '[options]' in stdout.getvalue().splitlines()[0]

    @pytest.mark.parametrize('canonical,mixed', [
        (['asset', 'resave', '/Game/A', '/Game/B', '--dry-run'],
         ['asset', 'resave', '/Game/A', '--dry-run', '/Game/B']),
        (['dependency', 'prepare', 'tracy', 'tracy-tools', '--config', 'debug'],
         ['dependency', 'prepare', 'tracy', '--config', 'debug', 'tracy-tools']),
    ])
    def test_variadic_selections_allow_options_between_names(self, canonical, mixed) -> None:
        registry = CommandRegistry()
        spec, expected = registry.parse(canonical)
        mixed_spec, actual = registry.parse(mixed)
        assert mixed_spec.name == spec.name
        assert comparable_namespace(actual) == comparable_namespace(expected)

    def test_intermixed_parsing_does_not_duplicate_repeated_options(self) -> None:
        from durin_dev_tool.commands.specification import argument
        registry = CommandRegistry(specifications=(CommandSpec(
            'probe', 'probe parsing', arguments=(
                argument('names', nargs='*'), argument('--tag', action='append', default=[]),
            ),
        ),))
        arguments = ['probe', 'first', '--tag', 'x', 'second', '--tag', 'y']
        for _ in range(2):
            _, namespace = registry.parse(arguments)
            assert namespace.names == ['first', 'second']
            assert namespace.tag == ['x', 'y']

    def test_intermixed_dependency_names_preserve_option_terminator(self) -> None:
        _, namespace = CommandRegistry().parse(['dependency', 'prepare', '--', '--all'])
        assert not namespace.all_dependencies
        assert namespace.libraries == ['--all']

    @pytest.mark.parametrize('command', ['create', 'dependency'])
    def test_bare_command_groups_show_help_without_executing(self, command) -> None:
        registry = CommandRegistry()
        stdout, stderr = io.StringIO(), io.StringIO()
        assert cli.run([command], registry=registry, repository_root=REPOSITORY_ROOT,
                       stdout=stdout, stderr=stderr) == 0
        assert stdout.getvalue().strip() == registry.format_command_help([command])
        assert stderr.getvalue() == ''
        with pytest.raises(DevToolError):
            registry.parse([command, 'unknown'])

    @pytest.mark.parametrize('arguments', [
        ['dependency', 'prepare', '--libs', 'tracy'],
        ['dependency', 'prepare', 'tracy', '--config', 'Debug'],
    ])
    def test_retired_dependency_syntax_is_rejected(self, arguments) -> None:
        with pytest.raises(DevToolError):
            CommandRegistry().parse(arguments)

    @pytest.mark.parametrize("command", [
        "cook --output-dir Saved/Cooked --target win64",
        "asset material-functions --project Sandbox/Sandbox.dproject",
        "asset material-template /Game/Materials/PBRSurfaceMaterial_MR --project Sandbox/Sandbox.dproject",
        "asset resave /Game/Characters",
        "asset material-rust --project Sandbox/Sandbox.dproject",
        "asset material-foundation --project Sandbox/Sandbox.dproject",
        "create module Sample --project Sandbox/Sandbox.dproject",
        "create project Sample --path Examples/Sample",
        "worktree prepare",
        "worktree remove ../Durin-worker",
    ])
    def test_previewable_commands_execute_by_default(self, command):
        registry = CommandRegistry()
        args = split_shell_command(command)
        assert registry.parse(args)[1].dry_run is False
        assert registry.parse([*args, "--dry-run"])[1].dry_run is True
        with pytest.raises(DevToolError):
            registry.parse([*args, "--apply"])

    @pytest.mark.parametrize('arguments', [
        ['asset', 'check'], ['asset', 'identity-audit'],
        ['test', 'CoreTests'], ['build', 'Core'], ['worktree', 'add', '../example'],
    ])
    def test_nonpreviewable_commands_reject_mutation_mode_flags(self, arguments) -> None:
        for flag in ('--dry-run', '--apply'):
            with pytest.raises(DevToolError):
                CommandRegistry().parse([*arguments, flag])

    def test_output_parameters_have_one_meaning(self) -> None:
        registry = CommandRegistry()
        _, build = registry.parse(['build', 'Core', '--log-mode', 'full', '--color', 'never'])
        assert build.output_mode == 'full'
        assert build.color == 'never'
        _, cook = registry.parse(['cook', '--output-dir', 'Build/Cook', '--format', 'json'])
        assert cook.output_path == Path('Build/Cook')
        assert cook.output_format == 'json'
        for command in (['asset'], ['asset', 'check'], ['asset', 'resave', '/Game']):
            _, report = registry.parse([*command, '--format', 'json'])
            assert report.output_format == 'json'

    @pytest.mark.parametrize('arguments', [
        ['build', '--output', 'full'], ['build', '--plain'], ['build', '--log', 'full'],
        ['cook', '--output', 'Build/Cook'], ['cook', '--output-dir', 'Build/Cook', '--json'],
        ['asset', '--json'], ['asset', 'resave', '/Game', '--json'],
        ['build', '--output-dir', 'Build/Cook'], ['build', '--format', 'json'],
        ['cook', '--output-dir', 'Build/Cook', '--log-mode', 'full'],
    ])
    def test_removed_or_inapplicable_output_options_are_rejected(self, arguments) -> None:
        with pytest.raises(DevToolError):
            CommandRegistry().parse(arguments)

    @pytest.mark.parametrize("command", ["build", "rebuild"])
    def test_positional_build_targets_and_default(self, command: str) -> None:
        from durin_dev_tool.build.handler import request_from_namespace

        registry = CommandRegistry()
        _, default = registry.parse([command])
        assert request_from_namespace(default).target == "all"
        _, selected = registry.parse([command, "Core", "--jobs", "2"])
        request = request_from_namespace(selected)
        assert request.target == "Core"
        assert request.context.jobs == 2
        with pytest.raises(DevToolError):
            registry.parse([command, "--target", "Core"])

    def test_run_separator_preserves_application_options_and_values(self) -> None:
        from durin_dev_tool.build.handler import request_from_namespace

        registry = CommandRegistry()
        arguments = ["--profile", "application-profile", "--project=Project With Spaces.dproject", "--", ""]
        _, namespace = registry.parse(["run", "--preset", "host-preset", "--", *arguments])
        request = request_from_namespace(namespace)
        assert request.context.preset == "host-preset"
        assert request.context.profile == ""
        assert request.run_arguments == tuple(arguments)
        for command in (["run"], ["run", "--"]):
            _, namespace = registry.parse(command)
            assert request_from_namespace(namespace).run_arguments == ()
        with pytest.raises(DevToolError):
            registry.parse(["run", "--args", "--exit-after-ticks=3"])
        _, namespace = registry.parse(["run", "unexpected"])
        with pytest.raises(BuildToolError, match="after 'run --'"):
            request_from_namespace(namespace)

    def test_documentation_is_not_a_devtool_command(self):
        registry = CommandRegistry()
        with pytest.raises(DevToolError):
            registry.parse(["doc", "list"])

    def test_help_groups_cover_all_commands_and_keep_advanced_options(self) -> None:
        registry = CommandRegistry()
        help_text = registry.format_help()
        for spec in registry.specifications:
            assert sum(line.split()[:1] == [spec.name] for line in help_text.splitlines()) == 1
        build_help = registry.format_command_help(["build"])
        assert build_help.index("options:") < build_help.index("advanced options:")
        assert "--preset" in build_help.split("advanced options:")[0]
        assert "--environment-setup" in build_help.split("advanced options:")[1]
        assert "DevTool build Core" in build_help


class TestCommandBoundaryContract:
    def test_repository_contexts_do_not_leak_between_services(
        self,
        tmp_path: Path,
    ) -> None:
        base = RepositoryContext.load(REPOSITORY_ROOT)
        first_root = tmp_path / "first"
        second_root = tmp_path / "second"
        first = base.at_root(first_root)
        second = base.at_root(second_root)
        for repository, name in ((first, "first"), (second, "second")):
            manifest_directory = repository.resolve(
                repository.config.paths.third_party_manifests
            )
            manifest_directory.mkdir(parents=True)
            (manifest_directory / f"{name}.json").write_text(
                f'{{"name": "{name}"}}',
                encoding="utf-8",
            )

        assert [item["name"] for item in bootstrap_manifests.load_manifests(first)] == [
            "first"
        ]
        assert [item["name"] for item in bootstrap_manifests.load_manifests(second)] == [
            "second"
        ]

    def test_registry_forwards_repository_root_streams_and_return_code(self) -> None:
        calls: list[tuple[Path, object, object, object, object]] = []

        def handler(namespace: object, **keywords: object) -> int:
            del namespace
            stdout = keywords["stdout"]
            stderr = keywords["stderr"]
            print("ordinary", file=stdout)
            print("diagnostic", file=stderr)
            calls.append(
                (
                    keywords["repository_root"],
                    stdout,
                    stderr,
                    keywords["repository_context"],
                    keywords["command_io"],
                )
            )
            return 7

        registry = CommandRegistry(
            specifications=(CommandSpec("probe", "probe boundary", "unused:handler"),),
        )
        roots = (Path("first-root"), Path("second-root"))
        with mock.patch.object(CommandSpec, "load_handler", return_value=handler):
            for root in roots:
                stdout = io.StringIO()
                stderr = io.StringIO()
                specification, namespace = registry.parse(["probe"])
                assert registry.execute(
                    specification,
                    namespace,
                    repository_root=root,
                    stdout=stdout,
                    stderr=stderr,
                ) == 7
                assert stdout.getvalue() == "ordinary\n"
                assert stderr.getvalue() == "diagnostic\n"
        assert [call[0] for call in calls] == list(roots)
        assert calls[0][1:] != calls[1][1:]
        assert all(isinstance(call[3], RepositoryContext) for call in calls)
        assert all(isinstance(call[4], CommandIO) for call in calls)
        assert [call[3].root for call in calls] == [
            (REPOSITORY_ROOT / root).resolve() for root in roots
        ]

    def test_registry_uses_supplied_context_and_io_without_rediscovery(self) -> None:
        repository = RepositoryContext.load(REPOSITORY_ROOT)
        command_io = CommandIO(io.StringIO(), io.StringIO(), color="never")
        observed: dict[str, object] = {}

        def handler(namespace: object, **keywords: object) -> int:
            del namespace
            observed.update(keywords)
            return 0

        registry = CommandRegistry(
            specifications=(CommandSpec("probe", "probe boundary", "unused:handler"),),
        )
        specification, namespace = registry.parse(["probe"])
        with mock.patch.object(CommandSpec, "load_handler", return_value=handler), mock.patch.object(
            RepositoryContext,
            "load",
            side_effect=AssertionError("repository context was rediscovered"),
        ):
            assert registry.execute(
                specification,
                namespace,
                repository_context=repository,
                command_io=command_io,
            ) == 0
        assert observed["repository_context"] is repository
        assert observed["command_io"] is command_io
        assert observed["stdout"] is command_io.stdout
        assert observed["stderr"] is command_io.stderr

    def test_build_error_structured_metadata_is_preserved(self) -> None:
        started = datetime(2026, 8, 13, 1, 2, 3, tzinfo=timezone.utc)
        ended = datetime(2026, 8, 13, 1, 2, 4, tzinfo=timezone.utc)
        error = BuildToolError(
            "failed",
            command=["cmake", "--build", "Build"],
            exit_code=9,
            recovery="rerun",
            output_excerpt="compiler output",
            log_path=Path("Build/command.log"),
            process_id=42,
            started_at_utc=started,
            ended_at_utc=ended,
        )
        assert str(error) == "failed"
        assert error.command == ["cmake", "--build", "Build"]
        assert error.exit_code == 9
        assert error.recovery == "rerun"
        assert error.output_excerpt == "compiler output"
        assert error.log_path == Path("Build/command.log")
        assert error.process_id == 42
        assert error.started_at_utc is started
        assert error.ended_at_utc is ended
