from . import build_request_fixtures as request_fixtures
import pytest
import io
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace
from unittest import mock
from durin_dev_tool.build import build_context, errors, models
from durin_dev_tool.build import core as build_core
from durin_dev_tool.build import native_test_registry, request_validation
from durin_dev_tool.build import runtime as build_runtime
from durin_dev_tool.build.output import BuildOutput


class TestCore:
    make_profile = staticmethod(request_fixtures.make_profile)
    make_preset = staticmethod(request_fixtures.make_preset)

    def test_test_action_rejects_non_test_preset(self) -> None:
        request = request_fixtures.command_request(models.Action.TEST, options=request_fixtures.TestActionOptions(target='CoreTests'))
        with pytest.raises(errors.BuildToolError, match='does not enable BUILD_TESTING'):
            request_validation.validate_request(request, self.make_preset(testing='OFF'))
    @pytest.mark.parametrize("report_enabled", [False, True])
    def test_compact_native_test_enables_gtest_brief_output(self, tmp_path_factory: pytest.TempPathFactory, report_enabled: bool) -> None:
        preset = self.make_preset()
        context = build_context.BuildContext(request_fixtures.command_request(models.Action.TEST, options=request_fixtures.TestActionOptions(target='CoreTests', filter='Core.*')), models.LocalConfig(), self.make_profile(), {'debug': preset}, preset, 'windows', environment={})
        context.request = replace(context.request, test_report_enabled=report_enabled)
        output = BuildOutput(color="never", output_mode=models.OutputMode.COMPACT, stdout=io.StringIO(), stderr=io.StringIO())
        directory = tmp_path_factory.mktemp('case')
        with mock.patch.object(build_runtime, '_context_paths', return_value=mock.Mock(root=directory)), \
             mock.patch.object(build_runtime, 'test_executable_path', return_value=directory / 'CoreTests.exe') as executable_path, mock.patch.object(build_runtime, 'run_command') as run:
            executable_path.return_value.touch()
            build_runtime.run_native_test(context, output)
        expected = [str(executable_path.return_value), '--gtest_filter=Core.*', '--gtest_brief=1']
        if report_enabled:
            expected.append(f'--gtest_output=xml:{directory / "Build/NativeTestResults/debug/CoreTests.xml"}')
        assert run.call_args.args[0] == expected
        assert run.call_args.kwargs['colorize_test_output']
    @pytest.mark.parametrize(
        ('resolved_host', 'expected_runner'),
        (('direct', 'run_native_test'), ('application', 'run_selected_native_tests')),
    )
    def test_exact_native_test_uses_registry_driven_strategy(
        self, resolved_host: str, expected_runner: str
    ) -> None:
        preset = self.make_preset()
        context = build_context.BuildContext(
            request_fixtures.command_request(
                models.Action.TEST,
                options=request_fixtures.TestActionOptions(target='LaunchTests'),
            ),
            models.LocalConfig(),
            self.make_profile(),
            {'debug': preset},
            preset,
            'windows',
            cmake='cmake',
            jobs=1,
            environment={},
        )
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        resolved = mock.Mock(
            names=('LaunchTests',),
            targets=(mock.Mock(resolved_execution_host=resolved_host, ordinary=True, kind="feature"),),
        )
        with (
            mock.patch.object(build_runtime, 'resolve_configured_selection', return_value=resolved) as resolve,
            mock.patch.object(build_runtime, 'run_native_test') as direct,
            mock.patch.object(build_runtime, 'run_selected_native_tests') as selected,
        ):
            build_runtime.run_exact_native_test(context, output)
        resolve.assert_called_once_with(context)
        runners = {'run_native_test': direct, 'run_selected_native_tests': selected}
        if resolved_host == "application":
            selected.assert_called_once_with(context, output, special_kind=None)
        else:
            direct.assert_called_once_with(context, output)
        runners[({'run_native_test', 'run_selected_native_tests'} - {expected_runner}).pop()].assert_not_called()
        assert context.resolved_test_targets == (
            ('LaunchTests',) if resolved_host == 'application' else ()
        )
    def test_all_native_tests_use_target_ctest_registration_and_report_mode(self, tmp_path) -> None:
        preset = self.make_preset()
        cmake = 'C:/Tools/CMake/bin/cmake.exe'
        context = build_context.BuildContext(request_fixtures.command_request(models.Action.TEST, options=request_fixtures.TestActionOptions(target='ALL', report_path=Path('Build/results.xml'), timeout_seconds=60)), models.LocalConfig(), self.make_profile(), {'debug': preset}, preset, 'windows', cmake=cmake, jobs=4, environment={'PATH': 'cached'})
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        build_directory = Path('Build/debug')
        with mock.patch.object(build_runtime, '_context_paths', return_value=mock.Mock(root=tmp_path, state_directory=tmp_path / 'state')), \
             mock.patch.object(build_runtime, 'preset_build_directory', return_value=build_directory), mock.patch.object(build_runtime, 'run_command') as run:
            build_runtime.run_all_native_tests(context, output)
        run.assert_called_once_with(
            [str(Path(cmake).with_name('ctest.exe')), '--test-dir', str(build_directory), '--output-on-failure', '--no-tests=error', '-j', '4', '-L', 'native-test-target', '-LE', 'native-test-characterization|native-test-qualification', '--timeout', '60', '--output-junit', str(tmp_path / 'Build/results.xml')],
            environment={'PATH': 'cached', 'GTEST_BRIEF': '1'},
            output=output,
            recovery_required_on_interrupt=False,
            interruption_message='Native test run was interrupted.',
            colorize_test_output=True,
            cwd=tmp_path,
            state_directory=tmp_path / 'state',
        )
    @pytest.mark.parametrize("workers", [None, 1, 7])
    def test_selected_set_uses_direct_ctest_registrations_and_report_path(self, workers, tmp_path) -> None:
        preset = self.make_preset()
        request = request_fixtures.command_request(
            models.Action.TEST,
            options=request_fixtures.TestActionOptions(
                target='@viewport',
            ),
        )
        request = replace(request, test_report_enabled=True, test_parallel_jobs=workers)
        context = build_context.BuildContext(
            request,
            models.LocalConfig(),
            self.make_profile(),
            {'debug': preset},
            preset,
            'windows',
            cmake=r'C:\Tools\CMake\bin\cmake.exe',
            jobs=4,
            environment={'PATH': 'cached'},
            resolved_test_targets=('MonaViewportTests', 'ViewportTests'),
        )
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        build_directory = Path('Build/debug')
        with mock.patch.object(build_runtime, '_context_paths', return_value=mock.Mock(root=tmp_path, state_directory=tmp_path / 'state')), \
             mock.patch.object(build_runtime, 'preset_build_directory', return_value=build_directory), mock.patch.object(build_runtime, 'run_command') as run:
            build_runtime.run_selected_native_tests(context, output)
        command = run.call_args.args[0]
        assert command[command.index('-j') + 1] == str(workers or 4)
        assert command[7:13] == [
            '-L',
            'native-test-target',
            '-LE',
            'native-test-characterization|native-test-qualification',
            '-R',
            r'^Durin\.NativeTestDirect\.(MonaViewportTests|ViewportTests)$',
        ]
        assert command[-2:] == [
            '--output-junit',
            str(tmp_path / 'Build/NativeTestResults/debug/viewport.xml'),
        ]
    def test_explicit_batch_builds_once_and_selects_whole_targets_or_characterization_cases(self, tmp_path):
        preset = self.make_preset()
        request = replace(request_fixtures.command_request(models.Action.TEST,
            options=request_fixtures.TestActionOptions(target="FirstTests")),
            additional_targets=("GpuTests", "ProbeTests"), test_parallel_jobs=2)
        context = build_context.BuildContext(request, models.LocalConfig(), self.make_profile(),
            {"debug": preset}, preset, "windows", cmake="cmake", jobs=4, environment={})
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        registry = mock.Mock()
        registry.target.side_effect = lambda name: SimpleNamespace(name=name) if name != "Missing" else None
        with mock.patch.object(native_test_registry, "load_native_test_registry", return_value=registry), \
             mock.patch.object(build_core, "preset_build_directory", return_value=tmp_path), \
             mock.patch.object(build_core, "cache_is_usable", return_value=True), \
             mock.patch.object(build_core, "run_command") as build, \
             mock.patch.object(build_runtime, "run_command") as run:
            assert build_core.cmake_build_target(context) == "FirstTests;GpuTests;ProbeTests"
            build_core.perform_action(context, output)
            build_runtime.run_selected_native_tests(context, output)
            build.assert_called_once()
            assert build.call_args.args[0][3:] == [
                "--target", "FirstTests", "GpuTests", "ProbeTests", "-j", "4"]
            run.assert_called_once()
            assert run.call_args.args[0][5:11] == [
                "-j", "2", "-L", "^(FirstTests|GpuTests|ProbeTests)$",
                "-L", "^(native-test-target|native-test-characterization)$"]
            context.request = replace(request, additional_targets=("Missing",))
            context.resolved_test_targets = ()
            with pytest.raises(errors.BuildToolError, match="Missing"):
                build_core.perform_action(context, output)
            build.assert_called_once()

    def test_selected_set_builds_only_resolved_cmake_targets(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        preset = self.make_preset()
        request = request_fixtures.command_request(
            models.Action.TEST,
            options=request_fixtures.TestActionOptions(target='@viewport'),
        )
        context = build_context.BuildContext(
            request,
            models.LocalConfig(),
            self.make_profile(),
            {'debug': preset},
            preset,
            'windows',
            cmake='cmake',
            jobs=4,
            environment={},
            resolved_test_targets=('MonaViewportTests', 'ViewportTests'),
        )
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        build_directory = Path(tmp_path_factory.mktemp('case'))
        with mock.patch.object(build_core, 'preset_build_directory', return_value=build_directory), mock.patch.object(build_core, 'cache_is_usable', return_value=True), mock.patch.object(build_core, 'run_command') as run:
            build_core.perform_action(context, output)
        assert run.call_args.args[0] == [
            'cmake',
            '--build',
            str(build_directory),
            '--target',
            'MonaViewportTests',
            'ViewportTests',
            '-j',
            '4',
        ]
    @pytest.mark.parametrize("case_filter", ["", "Suite.*:Other.Case-Suite.Slow?"])
    @pytest.mark.parametrize("workers,expected", [(None, 12), (1, 1), (4, 4)])
    def test_parallel_cases_select_all_or_google_test_globs(self, case_filter: str, workers, expected) -> None:
        preset = self.make_preset()
        request = replace(request_fixtures.command_request(models.Action.TEST,
            options=request_fixtures.TestActionOptions(target='MaterialCompilerTests')),
            test_isolate=True, test_parallel_jobs=workers, test_filter=case_filter)
        request_validation.validate_request(request, preset)
        context = build_context.BuildContext(request, models.LocalConfig(), self.make_profile(),
            {'debug': preset}, preset, 'windows', cmake='cmake', jobs=12,
            environment={}, resolved_test_targets=('MaterialCompilerTests',))
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        output.context(context)
        assert 'Build jobs: 12' in output.console.file.getvalue()
        assert f'Test scheduling slots: {expected}' in output.console.file.getvalue()
        with mock.patch.object(build_runtime, 'run_command') as run:
            build_runtime.run_selected_native_tests(context, output)
        command = run.call_args.args[0]
        assert command[command.index('-j') + 1] == str(expected)
        assert context.jobs == 12
        assert 'native-test-case' in command
        if case_filter:
            assert command[command.index('-R') + 1] == r'^(Suite\..*|Other\.Case)$'
            assert command[command.index('-E') + 1] == r'^(Suite\.Slow.)$'
            assert run.call_args.kwargs['environment']['GTEST_FILTER'] == case_filter
        else:
            assert '-R' not in command
            assert '-E' not in command

    def test_all_native_tests_reject_gtest_filter(self) -> None:
        request = request_fixtures.command_request(models.Action.TEST, options=request_fixtures.TestActionOptions(target='all', filter='Core.*'))
        with pytest.raises(errors.BuildToolError, match='named test target'):
            request_validation.validate_request(request, self.make_preset())
    @pytest.mark.parametrize("kind,registration", [
        ("qualification", "native-test-target"),
        ("characterization", "native-test-case"),
    ])
    def test_special_target_uses_registered_kind(self, kind, registration) -> None:
        preset = self.make_preset()
        request = request_fixtures.command_request(models.Action.TEST,
            options=request_fixtures.TestActionOptions(target="SpecialTests", filter="Suite.Case"))
        context = build_context.BuildContext(request, models.LocalConfig(), self.make_profile(),
            {"debug": preset}, preset, "windows", cmake="cmake", jobs=4, environment={})
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        target = mock.Mock(ordinary=False, kind=kind, resolved_execution_host="direct")
        selection = mock.Mock(names=("SpecialTests",), targets=(target,))
        with (
            mock.patch.object(build_runtime, "resolve_configured_selection", return_value=selection),
            mock.patch.object(build_runtime, "run_command") as run,
        ):
            build_runtime.run_exact_native_test(context, output)
            command = run.call_args.args[0]
            assert registration in command
            assert f"native-test-{kind}" in command
            assert any("SpecialTests" in arg for arg in command)
            assert run.call_args.kwargs["environment"]["GTEST_FILTER"] == "Suite.Case"
            context.request = replace(request, test_isolate=True)
            with pytest.raises(errors.BuildToolError, match="ordinary target"):
                build_runtime.run_exact_native_test(context, output)
            run.assert_called_once()

    def test_configure_preserves_cache_unless_fresh_is_requested(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        preset = self.make_preset()
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        directory = tmp_path_factory.mktemp('case')
        with mock.patch.object(build_core, 'preset_build_directory', return_value=Path(directory)), mock.patch.object(build_core, 'prepare_configure_dependencies') as prepare, mock.patch.object(build_core, 'require_english_msvc_ninja_prefix'), mock.patch.object(build_core, 'run_command') as run:
            context = build_context.BuildContext(request_fixtures.command_request(models.Action.CONFIGURE, options=request_fixtures.BuildActionOptions()), models.LocalConfig(), self.make_profile(), {'debug': preset}, preset, 'windows', cmake='cmake', environment={})
            build_core.perform_action(context, output)
            assert run.call_args.args[0] == ['cmake', '--preset', 'debug']
            context.request = replace(context.request, fresh=True)
            build_core.perform_action(context, output)
            assert run.call_args.args[0] == ['cmake', '--fresh', '--preset', 'debug']
            context.request = replace(
                context.request,
                fresh=False,
                defines=(
                    'DURIN_ENABLE_APPLICATION_TESTS=ON',
                    'DURIN_DHT_WORKERS=4',
                ),
            )
            build_core.perform_action(context, output)
            assert run.call_args.args[0] == [
                'cmake', '--preset', 'debug',
                '-DDURIN_ENABLE_APPLICATION_TESTS=ON',
                '-DDURIN_DHT_WORKERS=4',
            ]
            assert prepare.call_count == 3
    def test_configure_recovers_an_unusable_existing_cache_with_fresh(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        preset = self.make_preset()
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        directory = tmp_path_factory.mktemp('case')
        cache = Path(directory) / 'CMakeCache.txt'
        cache.write_text('CMAKE_MAKE_PROGRAM:FILEPATH=CMAKE_MAKE_PROGRAM-NOTFOUND\n', encoding='utf-8')
        with mock.patch.object(build_core, 'preset_build_directory', return_value=Path(directory)), mock.patch.object(build_core, 'prepare_configure_dependencies'), mock.patch.object(build_core, 'require_english_msvc_ninja_prefix'), mock.patch.object(build_core, 'run_command') as run:
            context = build_context.BuildContext(request_fixtures.command_request(models.Action.CONFIGURE, options=request_fixtures.BuildActionOptions()), models.LocalConfig(), self.make_profile(), {'debug': preset}, preset, 'windows', cmake='cmake', environment={})
            build_core.perform_action(context, output)
        assert run.call_args.args[0] == ['cmake', '--fresh', '--preset', 'debug']
    def test_all_native_tests_build_the_explicit_aggregate_target(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        preset = self.make_preset()
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        directory = Path(tmp_path_factory.mktemp('case'))
        (directory / 'CMakeCache.txt').write_text('CMAKE_MAKE_PROGRAM:FILEPATH=ninja\n', encoding='utf-8')
        (directory / 'build.ninja').touch()
        context = build_context.BuildContext(request_fixtures.command_request(models.Action.TEST, options=request_fixtures.TestActionOptions(target='ALL')), models.LocalConfig(), self.make_profile(), {'debug': preset}, preset, 'windows', cmake='cmake', jobs=4, environment={})
        with mock.patch.object(build_core, 'preset_build_directory', return_value=directory), mock.patch.object(build_core, 'ninja_uses_english_msvc_prefix', return_value=True), mock.patch.object(build_core, 'run_command') as run:
            build_core.perform_action(context, output)
        assert run.call_args.args[0] == ['cmake', '--build', str(directory), '--target', 'DurinNativeTests', '-j', '4']
    def test_failed_generator_cache_is_not_reused(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        directory = tmp_path_factory.mktemp('case')
        cache = Path(directory) / 'CMakeCache.txt'
        cache.write_text('CMAKE_MAKE_PROGRAM:FILEPATH=CMAKE_MAKE_PROGRAM-NOTFOUND\n', encoding='utf-8')
        assert not build_core.cache_is_usable(cache)
        cache.write_text('CMAKE_MAKE_PROGRAM:FILEPATH=ninja\n', encoding='utf-8')
        assert not build_core.cache_is_usable(cache)
        (Path(directory) / 'build.ninja').touch()
        assert build_core.cache_is_usable(cache)
    def test_build_fresh_configures_cache_without_ninja_graph(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        preset = self.make_preset()
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        directory = Path(tmp_path_factory.mktemp('case'))
        (directory / 'CMakeCache.txt').write_text(
            'CMAKE_MAKE_PROGRAM:FILEPATH=ninja\n', encoding='utf-8'
        )
        context = build_context.BuildContext(
            request_fixtures.command_request(
                models.Action.BUILD,
                options=request_fixtures.BuildActionOptions(target='all'),
            ),
            models.LocalConfig(),
            self.make_profile(),
            {'debug': preset},
            preset,
            'windows',
            cmake='cmake',
            jobs=4,
            environment={},
        )
        with mock.patch.object(
            build_core, 'preset_build_directory', return_value=directory
        ), mock.patch.object(
            build_core, 'prepare_configure_dependencies'
        ), mock.patch.object(
            build_core, 'require_english_msvc_ninja_prefix'
        ), mock.patch.object(build_core, 'run_command') as run:
            build_core.perform_action(context, output)
        assert run.call_args_list[0].args[0] == ['cmake', '--fresh', '--preset', 'debug']
        assert run.call_args_list[1].args[0] == [
            'cmake', '--build', str(directory), '--target', 'all', '-j', '4'
        ]
    def test_ninja_msvc_prefix_requires_english(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        directory = tmp_path_factory.mktemp('case')
        build_directory = Path(directory)
        rules = build_directory / 'CMakeFiles' / 'rules.ninja'
        rules.parent.mkdir()
        rules.write_text('msvc_deps_prefix = 注意: 包含文件:  \n', encoding='utf-8')
        assert not build_core.ninja_uses_english_msvc_prefix(build_directory)
        rules.write_text('msvc_deps_prefix = Note: including file:  \n', encoding='utf-8')
        assert build_core.ninja_uses_english_msvc_prefix(build_directory)
