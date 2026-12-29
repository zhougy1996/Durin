import io
import os
from dataclasses import replace
from pathlib import Path
from unittest import mock

import pytest

from durin_dev_tool.build import handler, request_validation
from durin_dev_tool.build import operations as build_operations
from durin_dev_tool.build.build_context import BuildContext
from durin_dev_tool.build.models import Action, LocalConfig, OutputMode
from durin_dev_tool.build.requests import LocationRequest, RequestContext, SimpleRequest
from durin_dev_tool.context import RepositoryContext
from durin_dev_tool.errors import DevToolError
from durin_dev_tool.registry import CommandRegistry
from durin_dev_tool.shell import run_shell, split_shell_command

from .build_request_fixtures import make_preset, make_profile, parse_build_request

REPOSITORY_ROOT = Path(__file__).resolve().parents[3]

class TestBuildRegistry:

    @pytest.mark.parametrize('selector', ['Win64-Release-DurinEditor', 'WIN64-DEBUG-DURINGAME', '2'])
    def test_direct_and_shell_preset_selection_resolve_identically(self, selector) -> None:
        repository = RepositoryContext.load(REPOSITORY_ROOT)
        request = parse_build_request(['status', '--preset', selector])
        with mock.patch.object(build_operations, 'prepare_toolchain_context') as prepare:
            direct = build_operations.acquire_request_context(request, session=None, repository_context=repository)
            shell = build_operations.acquire_request_context(request, session=build_operations.BuildSession(), repository_context=repository)
        assert direct.context.preset.name == shell.context.preset.name
        prepare.assert_not_called()

    @staticmethod
    def shell_context() -> BuildContext:
        profile = make_profile()
        presets = {name: make_preset(name) for name in profile.presets}
        return BuildContext(
            SimpleRequest(action=Action.SHELL), LocalConfig(), profile,
            presets, presets["debug"], "windows", repository=RepositoryContext.load(REPOSITORY_ROOT),
        )

    @pytest.fixture
    def preset_context(self):
        context = self.shell_context()
        with mock.patch.object(build_operations, "create_build_context", return_value=context):
            yield context
    def run_commands(self, *commands):
        lines = iter((*commands, "exit"))
        stdout, stderr = io.StringIO(), io.StringIO()
        assert run_shell(
            registry=CommandRegistry(), repository_root=REPOSITORY_ROOT,
            stdout=stdout, stderr=stderr, input_func=lambda _: next(lines),
        ) == 0
        assert not stderr.getvalue()
        return stdout.getvalue()

    def test_direct_and_shell_entry_paths_dispatch_identical_requests(self) -> None:
        registry = CommandRegistry()
        commands = (
            'stop --color never',
            'presets --profile windows-msvc-x64 --preset win-msvc-x64-debug',
            'preset win-msvc-x64-release --color never',
            'status --jobs 8',
            'path runtime --preset win-msvc-x64-debug',
            'open runtime --preset win-msvc-x64-debug',
            'configure --fresh -DFEATURE=ON --define LIMIT=4 --jobs 8',
            'build Core --log-mode compact',
            'clean --color never',
            'recover --cmake cmake',
            'purge --all-presets --yes',
            'rebuild all',
            'test CoreTests Core.*',
            'test all --report Build/results.xml',
            'run --project "Examples/Sandbox/Sandbox.dproject" -- --scene Sample',
        )
        stdout = io.StringIO()
        stderr = io.StringIO()

        with mock.patch.object(handler, "execute_request", return_value=0) as dispatch:
            for command in commands:
                specification, namespace = registry.parse(split_shell_command(command))
                assert registry.execute(
                    specification,
                    namespace,
                    repository_root=REPOSITORY_ROOT,
                    stdout=stdout,
                    stderr=stderr,
                ) == 0
            direct = [call.args[0] for call in dispatch.call_args_list]
            assert len(direct) == len(commands)
            dispatch.reset_mock()
            self.run_commands(*commands)
            assert [call.args[0] for call in dispatch.call_args_list] == direct

    @pytest.mark.parametrize("extra,parallel", [([], False), (["--isolate"], True), (["--isolate", "--test-jobs", "4"], True)])
    @pytest.mark.parametrize("report_args,path", [(["--report"], True), (["--report", "Build/out.xml"], Path("Build/out.xml"))])
    def test_report_does_not_change_execution(self, extra, parallel, report_args, path) -> None:
        request = parse_build_request(["test", "MaterialCompilerTests", *extra, *report_args])
        assert request.test_report == path
        assert request.test_isolate is parallel

    @pytest.mark.parametrize("action", ["build", "rebuild", "test"])
    def test_named_batch_keeps_first_occurrence(self, action):
        args = ["--test-jobs", "2"] if action == "test" else ["--jobs", "2"]
        request = parse_build_request(
            [action, "FirstTests", *args, "OtherTests", "FirstTests", "ThirdTests", "OtherTests"])
        request_validation.validate_request(request, make_preset())
        targets = request.targets if action == "test" else (request.target, *request.additional_targets)
        assert targets == ("FirstTests", "OtherTests", "ThirdTests")

    @pytest.mark.parametrize("command", [
        "build Core all", "build Core clean", "build Core Bad;Name",
        "test FirstTests @viewport", "test all OtherTests", "test list query OtherTests",
        "test FirstTests OtherTests Suite.*", "test FirstTests OtherTests --isolate",
    ])
    def test_batch_rejects_mixed_selections(self, command):
        with pytest.raises(DevToolError):
            request = parse_build_request(command.split())
            request_validation.validate_request(request, make_preset())

    def test_parallel_cases_keep_build_jobs_independent(self) -> None:
        request = parse_build_request(
            ["test", "MaterialCompilerTests", "--isolate", "--test-jobs", "4"])
        assert request.test_isolate
        assert request.test_parallel_jobs == 4
        assert request.test_filter == ""
        assert request.context.jobs is None

    @pytest.mark.parametrize("selection", ["MaterialCompilerTests", "@viewport", "all"])
    def test_scheduling_and_report_do_not_enable_isolation(self, selection) -> None:
        request = parse_build_request(
            ["test", selection, "--test-jobs", "4", "--report"])
        preset = make_preset()
        request_validation.validate_request(request, preset)
        assert not request.test_isolate
        assert request.test_parallel_jobs == 4
        assert request.context.jobs is None
        assert request.test_report is True

    @pytest.mark.parametrize("extra", [["--report"], ["--test-jobs", "4"], ["--isolate"]])
    def test_list_rejects_execution_options(self, extra):
        with pytest.raises(DevToolError):
            request = parse_build_request(["test", "list", "@viewport", *extra])
            request_validation.validate_request(request, make_preset())

    @pytest.mark.parametrize("selection", ["all", "@viewport"])
    @pytest.mark.parametrize("extra", [["Suite.*"], ["--isolate"]])
    def test_case_options_require_exact_target(self, selection, extra):
        request = parse_build_request(["test", selection, *extra])
        with pytest.raises(DevToolError, match="named test target"):
            request_validation.validate_request(request, make_preset())

    @pytest.mark.parametrize("workers", ["0", "257", "-1"])
    def test_parallel_rejects_invalid_concurrency(self, workers) -> None:
        with pytest.raises(DevToolError):
            parse_build_request(["test", "MaterialCompilerTests", "--test-jobs", workers])

    @pytest.mark.parametrize("query", ["", "@viewport"])
    def test_listing_is_read_only(self, query):
        request = parse_build_request(["test", "list", *query.split()])
        assert request.test_query == query
        assert not request.requires_toolchain

    def test_discovery_commands_reject_child_output_mode(self) -> None:
        registry = CommandRegistry()
        for command in ('presets', 'status', 'path root', 'open root', 'purge'):
            with pytest.raises(DevToolError, match='unrecognized arguments'):
                registry.parse([*split_shell_command(command), '--log-mode', 'full'])

    def test_removed_compatibility_inputs_are_rejected(self) -> None:
        registry = CommandRegistry()
        for command in (
            'open-runtime', 'build --target Core', 'rebuild --target Core',
            'run --args --exit-after-ticks=3', 'run --exit-after-ticks=3',
            'test CoreTests --timeout 45',
            'test all --include-direct',
            'test all --explain',
            'test all --mode stress',
            'test CoreTests --mode qualification',
            'test CoreTests --mode characterization',
            'test MaterialCompilerTests --filter Suite.Case',
            'test MaterialCompilerTests --mode report',
            'test MaterialCompilerTests --mode routine',
            'test MaterialCompilerTests --mode isolation',
            'test MaterialCompilerTests --parallel 4',
            'test MaterialCompilerTests --jobs 4',
            'test --target CoreUtilityTests',
            'test all --granularity hybrid',
            'test all --ctest-regex Core',
            'test all --schedule-random',
            'test all --output-junit Build/results.xml',
        ):
            with pytest.raises(DevToolError):
                registry.parse(split_shell_command(command))

    def test_path_request_requires_one_location_or_all(self) -> None:
        assert parse_build_request(['path', 'root']) == LocationRequest(
            action=Action.PATH, location='root'
        )
        assert parse_build_request(['path', '--all']) == LocationRequest(
            action=Action.PATH, all_locations=True
        )
        with pytest.raises(build_operations.BuildToolError, match='either one location or --all'):
            parse_build_request(['path'])
        with pytest.raises(build_operations.BuildToolError, match='either one location or --all'):
            parse_build_request(['path', 'root', '--all'])

    def test_help_accepts_nested_command_operands(self) -> None:
        registry = CommandRegistry()
        specification, namespace = registry.parse(['help', 'worktree', 'add'])
        assert specification.name == 'help'
        assert namespace.command_path == ['worktree', 'add']

    def test_omitted_status_context_options_remain_empty(self) -> None:
        request = parse_build_request(['status'])
        assert request.context == RequestContext()

    def test_build_commands_are_case_insensitive_and_keep_slash_aliases(self) -> None:
        canonical = parse_build_request(["build", "Core"])
        assert canonical == parse_build_request(["BUILD", "Core"])
        assert canonical == parse_build_request(["/build", "Core"])
    def test_build_output_options_do_not_need_agent_preset(self) -> None:
        registry = CommandRegistry()
        request = parse_build_request(['build'])
        assert request.color == 'auto'
        assert request.output_mode is OutputMode.AUTO
        explicit = parse_build_request(['build', '--color', 'never', '--log-mode', 'compact'])
        assert explicit.color == 'never'
        assert explicit.output_mode is OutputMode.COMPACT
        for command in ('configure', 'build', 'clean', 'recover', 'rebuild', 'test'):
            help_text = registry.format_command_help((command,))
            assert '--agent' not in help_text
            assert '--log-mode' in help_text

    def test_shell_preset_switch_preserves_prepared_environment(self, preset_context):
        preset_context.cmake = "cmake"
        preset_context.jobs = 4
        preset_context.environment = {"PATH": "cached"}
        with mock.patch.object(build_operations, "execute_context") as execute:
            self.run_commands("build Core", "preset release", "build Core")
        contexts = [call.args[0] for call in execute.call_args_list]
        assert [context.preset.name for context in contexts] == ["debug", "release"]
        assert all(context.environment == {"PATH": "cached"} for context in contexts)

    def test_shell_selects_numeric_preset_and_keeps_processing_commands(self, preset_context):
        output = self.run_commands("presets", "status", "preset 2", "preset")
        assert "Parallel jobs:" in output
        assert 'CMake preset selected: "release"' in output
        assert 'CMake preset: "release"' in output

    @pytest.mark.parametrize("selector", ["2", "release"])
    def test_direct_preset_inspects_without_selecting(self, selector, preset_context):
        registry = CommandRegistry()
        spec, namespace = registry.parse(["preset", selector, "--color", "never"])
        stdout, stderr = io.StringIO(), io.StringIO()
        assert registry.execute(
            spec, namespace, repository_root=REPOSITORY_ROOT, stdout=stdout, stderr=stderr,
        ) == 0
        assert 'CMake preset: "release"' in stdout.getvalue()
        assert "selected" not in stdout.getvalue()
        assert not stderr.getvalue()

    def test_nested_help_uses_registered_leaf_parser(self) -> None:
        registry = CommandRegistry()
        build_help = registry.format_command_help(('build',))
        worktree_help = registry.format_command_help(('worktree', 'add'))
        assert 'DevTool build' in build_help
        assert 'TARGET' in build_help
        assert 'DevTool worktree add' in worktree_help
        assert '--branch' in worktree_help

    def test_shell_bare_group_displays_help_and_continues(self) -> None:
        assert "DevTool dependency" in self.run_commands("dependency")

    def test_styled_preset_table_highlights_state_without_changing_plain_output(self) -> None:
        context = self.shell_context()
        presets = ('Win64-Debug-DurinEditor', 'Win64-Release-DurinEditor')
        context.profile = replace(context.profile, presets=presets, default_preset=presets[0])
        styled_stdout = io.StringIO()
        with mock.patch.dict(os.environ):
            os.environ.pop('NO_COLOR', None)
            os.environ['TERM'] = 'xterm-256color'
            styled_output = build_operations.BuildOutput(
                stdout=styled_stdout,
                stderr=io.StringIO(),
                force_terminal=True,
            )
        build_operations.show_presets(styled_output, context, context.profile.default_preset)

        plain_stdout = io.StringIO()
        plain_output = build_operations.BuildOutput(
            color="never",
            stdout=plain_stdout,
            stderr=io.StringIO(),
        )
        build_operations.show_presets(plain_output, context, context.profile.default_preset)

        assert 'debug-editor' not in styled_stdout.getvalue()
        assert 'release-editor' not in styled_stdout.getvalue()
        assert 'Win64-Debug-DurinEditor' in styled_stdout.getvalue()
        assert '\x1b[' in styled_stdout.getvalue()
        assert '\x1b[1;32m' in styled_stdout.getvalue()
        assert plain_stdout.getvalue().splitlines() == [
            '   1  Win64-Debug-DurinEditor [default, current]',
            '   2  Win64-Release-DurinEditor',
        ]
