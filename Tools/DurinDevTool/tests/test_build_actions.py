from . import build_request_fixtures as request_fixtures
import pytest
import io
import json
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from uuid import uuid4
import os
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace
from unittest import mock
from durin_dev_tool.build import build_context, errors, models
from durin_dev_tool.build import core as build_core
from durin_dev_tool.build import native_test_registry, operations, recovery, request_validation
from durin_dev_tool.build import runtime as build_runtime
from durin_dev_tool.build.output import BuildOutput
from durin_dev_tool.build import config_io, settings, toolchain_context
from durin_dev_tool.context import RepositoryContext


def selection(*names):
    return tuple(SimpleNamespace(name=name, kind="ordinary", ordinary=True) for name in names)


class TestCore:
    make_profile = staticmethod(request_fixtures.make_profile)
    make_preset = staticmethod(request_fixtures.make_preset)

    @pytest.mark.parametrize("present", [True, False])
    def test_status_checks_tool_paths_without_running_setup(self, tmp_path, present, monkeypatch):
        monkeypatch.setattr(operations, "slot_usage", lambda _: None)
        monkeypatch.delenv(settings.JOBS_ENV_VAR, raising=False)
        script = tmp_path / "VsDevCmd.bat"
        cmake = tmp_path / "cmake.exe"
        if present:
            script.touch()
            cmake.touch()
        request = request_fixtures.parse_build_request(["status", "--cmake", str(cmake)])
        config = models.LocalConfig(environment_setup=models.EnvironmentSetup(str(script)))
        profile = replace(self.make_profile(), environment_provider=models.EnvironmentProvider.VISUAL_STUDIO)
        preset = self.make_preset()
        context = build_context.BuildContext(request, config, profile, {"debug": preset}, preset, "windows")
        stdout = io.StringIO()
        operations.show_status(BuildOutput(color="never", stdout=stdout, stderr=io.StringIO()), context)
        report = stdout.getvalue()
        assert "unresolved" not in report
        assert "Jobs in use: unavailable" in report
        assert "Recovery state:" in report
        if present:
            assert f"Toolchain context: Visual Studio (configured) - {script}" in report
            assert f"CMake: {cmake.resolve()}" in report
        else:
            assert "missing setup script" in report
            assert "CMake: unavailable" in report
            assert str(cmake) in report
        assert context.environment is None

    @pytest.mark.parametrize("args,env,configured,jobs,state", [
        ([], "", 0, "4 shared", "enabled"),
        ([], "", 5, "5", "disabled"),
        ([], "3", 0, "3", "disabled"),
        (["--jobs", "2"], "3", 0, "2", "disabled"),
        ([], "bad", 0, "DURIN_AGENT_JOBS must", "unavailable"),
    ])
    def test_status_reports_scheduling_without_toolchain(self, monkeypatch, tmp_path, args, env, configured, jobs, state):
        usage = mock.Mock(return_value=build_core.jobserver.SlotUsage(1, 4))
        monkeypatch.setattr(operations, "slot_usage", usage)
        monkeypatch.setenv(settings.JOBS_ENV_VAR, env)
        monkeypatch.setattr(os, "cpu_count", lambda: 8)
        path = tmp_path / "ninja.exe"
        monkeypatch.setattr(operations.ninja, "windows_path", lambda: path)
        request = request_fixtures.parse_build_request(["status", *args])
        preset = self.make_preset()
        context = build_context.BuildContext(request, models.LocalConfig(jobs=configured), self.make_profile(),
            {"debug": preset}, preset, "windows")
        stdout = io.StringIO()
        operations.show_status(BuildOutput(color="never", stdout=stdout, stderr=io.StringIO()), context)
        report = stdout.getvalue()
        assert f"Ninja: {operations.ninja.VERSION} (managed, missing or invalid)" in report
        assert f"Parallel jobs: {jobs}" in report
        assert f"Jobserver: {state}" in report
        if state == "enabled":
            usage.assert_called_once_with(6)
            assert "Jobs in use: 3 / 4 (75%)" in report
            assert "Jobs available: 1" in report
        else:
            usage.assert_not_called()
            assert "Jobs in use" not in report
        assert "Recovery state:" in report
        assert not path.exists()

    def test_test_action_rejects_non_test_preset(self) -> None:
        request = request_fixtures.command_request(models.Action.TEST, options=request_fixtures.TestActionOptions(target='CoreTests'))
        with pytest.raises(errors.BuildToolError, match='does not enable BUILD_TESTING'):
            request_validation.validate_request(request, self.make_preset(testing='OFF'))

    @pytest.mark.parametrize("kind", ["ordinary", "qualification", "characterization"])
    def test_single_target_uses_ctest_for_filtering_and_junit(self, tmp_path, kind):
        preset = self.make_preset()
        request = request_fixtures.command_request(models.Action.TEST, options=request_fixtures.TestActionOptions(
            target="CoreTests", filter="Suite.Case", report_path=tmp_path / "results.xml"))
        context = build_context.BuildContext(request, models.LocalConfig(), self.make_profile(),
            {"debug": preset}, preset, "windows", cmake="cmake", jobs=4, environment={"PATH": "cached"})
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        target = SimpleNamespace(name="CoreTests", kind=kind)
        with mock.patch.object(build_runtime, "run_command") as run:
            build_runtime.run_native_tests(context, output, (target,))
        command = run.call_args.args[0]
        assert command[0] == "ctest"
        assert "^(CoreTests)$" in command
        assert "^(native-test-target|kind-characterization)$" in command
        assert (r"^gtest-(Suite\.Case)$" in command) == (kind == "characterization")
        assert "--timeout" not in command
        assert command[-2:] == ["--output-junit", str(tmp_path / "results.xml")]
        assert run.call_args.kwargs["environment"]["GTEST_FILTER"] == "Suite.Case"
        assert run.call_args.kwargs["environment"]["GTEST_BRIEF"] == "1"

    def test_all_native_tests_use_target_ctest_registration_and_report_mode(self, tmp_path) -> None:
        preset = self.make_preset()
        cmake = 'C:/Tools/CMake/bin/cmake.exe'
        context = build_context.BuildContext(request_fixtures.command_request(models.Action.TEST, options=request_fixtures.TestActionOptions(target='ALL', report_path=Path('Build/results.xml'))), models.LocalConfig(), self.make_profile(), {'debug': preset}, preset, 'windows', cmake=cmake, jobs=4, environment={'PATH': 'cached'})
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        build_directory = Path('Build/debug')
        with mock.patch.object(build_runtime, '_context_paths', return_value=mock.Mock(root=tmp_path, state_directory=tmp_path / 'state')), \
             mock.patch.object(build_runtime, 'preset_build_directory', return_value=build_directory), mock.patch.object(build_runtime, 'run_command') as run:
            build_runtime.run_native_tests(context, output, selection("CoreTests"))
        run.assert_called_once_with(
            [str(Path(cmake).with_name('ctest.exe')), '--test-dir', str(build_directory), '--output-on-failure', '--no-tests=error', '-j', '4', '-L', '^native-test-target$', '-L', '^kind-ordinary$', '--output-junit', str(tmp_path / 'Build/results.xml')],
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
        request = replace(request, test_report=True, test_parallel_jobs=workers)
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
        )
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        build_directory = Path('Build/debug')
        with mock.patch.object(build_runtime, '_context_paths', return_value=mock.Mock(root=tmp_path, state_directory=tmp_path / 'state')), \
             mock.patch.object(build_runtime, 'preset_build_directory', return_value=build_directory), mock.patch.object(build_runtime, 'run_command') as run:
            build_runtime.run_native_tests(context, output, selection("MonaViewportTests", "ViewportTests"))
        command = run.call_args.args[0]
        assert command[command.index('-j') + 1] == str(workers or 4)
        assert command[7:11] == [
            "-L", "^(MonaViewportTests|ViewportTests)$",
            "-L", "^(native-test-target|kind-characterization)$",
        ]
        assert command[-2:] == [
            '--output-junit',
            str(tmp_path / 'Build/NativeTestResults/debug/viewport.xml'),
        ]
    def test_explicit_batch_builds_once_and_selects_whole_targets_or_characterization_cases(self, tmp_path):
        preset = self.make_preset()
        request = request_fixtures.NativeTestRequest(
            targets=("FirstTests", "GpuTests", "ProbeTests"), test_parallel_jobs=2)
        context = build_context.BuildContext(request, models.LocalConfig(), self.make_profile(),
            {"debug": preset}, preset, "windows", cmake="cmake", jobs=4, environment={})
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        registry = mock.Mock()
        registry.target.side_effect = lambda name: SimpleNamespace(name=name) if name != "Missing" else None
        with mock.patch.object(native_test_registry, "load_native_test_registry", return_value=registry), \
             mock.patch.object(build_core, "preset_build_directory", return_value=tmp_path), \
             mock.patch.object(build_core, "build_tree_state", return_value=build_core.BuildTreeState.CURRENT), \
             mock.patch.object(build_core, "run_command") as build, \
             mock.patch.object(build_runtime, "run_command") as run:
            resolved = build_core.perform_action(context, output)
            build_runtime.run_native_tests(context, output, resolved)
            assert build.call_count == 2
            assert build.call_args_list[0].args[0][-1] == "build.ninja"
            assert not build.call_args_list[0].kwargs.get("compiling")
            assert build.call_args.kwargs["compiling"]
            assert not run.call_args.kwargs.get("compiling")
            assert build.call_args.args[0][3:] == [
                "--target", "FirstTests", "GpuTests", "ProbeTests", "-j", "4"]
            run.assert_called_once()
            assert run.call_args.args[0][5:11] == [
                "-j", "2", "-L", "^(FirstTests|GpuTests|ProbeTests)$",
                "-L", "^(native-test-target|kind-characterization)$"]
            context.request = replace(request, targets=("FirstTests", "Missing"))
            with pytest.raises(errors.BuildToolError, match="Missing"):
                build_core.perform_action(context, output)
            assert build.call_count == 3
            assert build.call_args.args[0][-1] == "build.ninja"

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
        )
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        build_directory = Path(tmp_path_factory.mktemp('case'))
        resolved = selection("MonaViewportTests", "ViewportTests")
        marker = build_directory / "interrupted.json"
        events = []
        with (
            mock.patch.object(build_core, "preset_build_directory", return_value=build_directory),
            mock.patch.object(build_core, "configure_build_tree", side_effect=lambda *a, **kw: events.append("configure")),
            mock.patch.object(build_core, "resolve_configured_selection",
                              side_effect=lambda c: events.append("resolve") or resolved),
            mock.patch.object(build_core, "run_command", side_effect=lambda *a, **kw: events.append("build")) as run,
        ):
            assert build_core.perform_action(context, output, marker_file=marker) is resolved
        assert events == ["configure", "resolve", "build"]
        assert recovery.recoverable_target(marker) == "MonaViewportTests;ViewportTests"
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
            environment={})
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        output.context(context)
        assert 'Build jobs: 12' in output.console.file.getvalue()
        assert f'Test scheduling slots: {expected}' in output.console.file.getvalue()
        with mock.patch.object(build_runtime, 'run_command') as run:
            build_runtime.run_native_tests(context, output, selection("MaterialCompilerTests"))
        command = run.call_args.args[0]
        assert command[command.index('-j') + 1] == str(expected)
        assert context.jobs == 12
        assert '^native-test-case$' in command
        if case_filter:
            assert command[-4:] == ['-L', r'^gtest-(Suite\..*|Other\.Case)$',
                                   '-LE', r'^gtest-(Suite\.Slow.)$']
            assert run.call_args.kwargs['environment']['GTEST_FILTER'] == case_filter
        else:
            assert command.count('-L') == 2
            assert '-LE' not in command

    def test_all_native_tests_reject_gtest_filter(self) -> None:
        request = request_fixtures.command_request(models.Action.TEST, options=request_fixtures.TestActionOptions(target='all', filter='Core.*'))
        with pytest.raises(errors.BuildToolError, match='named test target'):
            request_validation.validate_request(request, self.make_preset())
    @pytest.mark.parametrize("kind", ["qualification", "characterization"])
    def test_special_target_rejects_isolation_before_build(self, kind):
        request = replace(request_fixtures.command_request(models.Action.TEST,
            options=request_fixtures.TestActionOptions(target="SpecialTests")), test_isolate=True)
        registry = mock.Mock()
        registry.target.return_value = SimpleNamespace(name="SpecialTests", kind=kind, ordinary=False)
        with mock.patch.object(native_test_registry, "load_native_test_registry", return_value=registry):
            with pytest.raises(errors.BuildToolError, match="ordinary target"):
                native_test_registry.resolve_configured_selection(SimpleNamespace(request=request))

    @pytest.mark.skipif(os.name != "nt", reason="Windows managed tool cache")
    def test_managed_ninja_builds_a_new_preset(self, tmp_path, monkeypatch):
        if not build_core.ninja.windows_path().is_file():
            pytest.skip("Managed Ninja not installed")
        monkeypatch.setattr(build_core.jobserver, "_NAME", f"Durin.Test.{uuid4().hex}")
        monkeypatch.setattr(build_core.jobserver, "_WAIT_LIMIT", 5)
        monkeypatch.delenv(settings.JOBS_ENV_VAR, raising=False)
        monkeypatch.setattr(os, "cpu_count", lambda: 4)
        preset = self.make_preset()
        (tmp_path / "CMakePresets.json").write_text(json.dumps({
            "version": 3,
            "configurePresets": [{"name": "debug", "generator": "Ninja", "binaryDir": "${sourceDir}/Build/debug"}],
        }))
        (tmp_path / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.24)\nproject(Probe NONE)\n"
            "set(DURIN_BUILD_RULES_VERSION 1 CACHE INTERNAL \"\")\n"
            "add_custom_target(Probe DEPENDS first second third)\n"
            "foreach(name first second third)\n"
            f'  add_custom_target(${{name}} COMMAND "{Path(sys.executable).as_posix()}" '
            '"${CMAKE_SOURCE_DIR}/probe.py" ${name} VERBATIM)\n'
            "endforeach()\n"
        )
        (tmp_path / "probe.py").write_text(
            "import os, sys, time\n"
            "from pathlib import Path\n"
            "assert '--jobserver-auth=Durin.Test.' in os.environ['MAKEFLAGS']\n"
            "Path(sys.argv[1]).touch()\n"
            "time.sleep(0.35)\n"
        )
        request = request_fixtures.command_request(
            models.Action.BUILD, options=request_fixtures.BuildActionOptions(target="Probe"))
        config = config_io.load_local_config(settings.default_build_paths().local_config_file)
        context = build_context.BuildContext(
            request, replace(config, jobs=0, environment_setup=models.EnvironmentSetup()), self.make_profile(),
            {"debug": preset}, preset, "windows", repository=RepositoryContext.load().at_root(tmp_path))
        toolchain_context.prepare_toolchain_context(context)
        monkeypatch.setattr(build_core, "prepare_configure_dependencies", lambda *_: None)
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        assert context.shared_jobs and context.jobs == 2
        build = tmp_path / "Build/debug"
        # Simulate another checkout holding one slot until this Ninja starts work.
        with ThreadPoolExecutor(max_workers=1) as pool:
            with build_core.jobserver.shared_environment({}, 2, output.info):
                running = pool.submit(build_core.perform_action, context, output)
                deadline = time.monotonic() + 30
                while not any((build / name).exists() for name in ("first", "second", "third")):
                    if running.done():
                        running.result()
                        pytest.fail("No build task started")
                    assert time.monotonic() < deadline
                    time.sleep(0.02)
            running.result()
        assert (build / "first").exists() and (build / "second").exists()

        # Ninja logs both absolute and relative outputs for the same command.
        rows = (build / ".ninja_log").read_text().splitlines()
        times = sorted(tuple(map(int, row.split()[:2])) for row in rows if "\tCMakeFiles/" in row)
        (_, first_end), (second_start, second_end), (third_start, _) = times
        assert first_end <= second_start <= third_start < second_end
        cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
        assert f"CMAKE_MAKE_PROGRAM:FILEPATH={build_core.ninja.windows_path().as_posix()}" in cache
        build_core.perform_action(context, output)

    def test_managed_ninja_requires_explicit_migration(self, tmp_path, monkeypatch):
        preset = self.make_preset()
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        path = tmp_path / "shared tools" / "ninja.exe"
        context = build_context.BuildContext(
            request_fixtures.command_request(models.Action.CONFIGURE, options=request_fixtures.BuildActionOptions()),
            models.LocalConfig(), self.make_profile(), {"debug": preset}, preset, "windows",
            cmake="cmake", managed_ninja=path,
        )
        monkeypatch.setattr(build_core, "preset_build_directory", lambda *a, **kw: tmp_path)
        cache = tmp_path / "CMakeCache.txt"
        old = "CMAKE_MAKE_PROGRAM:FILEPATH=C:/VS/ninja.exe"
        cache.write_text(old)
        with (
            mock.patch.object(build_core.ninja, "ensure_installed") as install,
            mock.patch.object(build_core, "prepare_configure_dependencies"),
            mock.patch.object(build_core, "require_english_msvc_ninja_prefix"),
            mock.patch.object(build_core, "run_command") as run,
        ):
            with pytest.raises(errors.BuildToolError, match="Cached Ninja") as error:
                build_core.perform_action(context, output)
            assert "--fresh --preset debug" in error.value.recovery
            assert cache.read_text() == old
            install.assert_not_called()
            run.assert_not_called()
            context.request = replace(context.request, fresh=True)
            build_core.perform_action(context, output)
            install.assert_called_once_with(path)
            assert run.call_args.args[0] == [
                "cmake", "--fresh", "--preset", "debug", f"-DCMAKE_MAKE_PROGRAM:FILEPATH={path.as_posix()}"]
            context.request = replace(context.request, defines=("CMAKE_MAKE_PROGRAM:FILEPATH=other",))
            with pytest.raises(errors.BuildToolError, match="manages"):
                build_core.perform_action(context, output)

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
        with (directory / 'CMakeCache.txt').open('a', encoding='utf-8') as cache:
            cache.write(f'DURIN_BUILD_RULES_VERSION:INTERNAL={build_core.BUILD_RULES_VERSION}\n')
        (directory / 'build.ninja').touch()
        context = build_context.BuildContext(request_fixtures.command_request(models.Action.TEST, options=request_fixtures.TestActionOptions(target='ALL')), models.LocalConfig(), self.make_profile(), {'debug': preset}, preset, 'windows', cmake='cmake', jobs=4, environment={})
        with mock.patch.object(build_core, 'preset_build_directory', return_value=directory), mock.patch.object(build_core, 'ninja_uses_english_msvc_prefix', return_value=True), mock.patch.object(build_core, 'run_command') as run, mock.patch.object(build_core, 'resolve_configured_selection', return_value=selection('CoreTests')):
            build_core.perform_action(context, output)
        assert run.call_args.args[0] == ['cmake', '--build', str(directory), '--target', 'DurinNativeTests', '-j', '4']
    def test_failed_generator_cache_is_not_reused(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        directory = tmp_path_factory.mktemp('case')
        cache = Path(directory) / 'CMakeCache.txt'
        cache.write_text('CMAKE_MAKE_PROGRAM:FILEPATH=CMAKE_MAKE_PROGRAM-NOTFOUND\n', encoding='utf-8')
        assert build_core.build_tree_state(cache) is build_core.BuildTreeState.UNUSABLE
        cache.write_text('CMAKE_MAKE_PROGRAM:FILEPATH=ninja\n', encoding='utf-8')
        assert build_core.build_tree_state(cache) is build_core.BuildTreeState.UNUSABLE
        (Path(directory) / 'build.ninja').touch()
        assert build_core.build_tree_state(cache) is build_core.BuildTreeState.NEEDS_CONFIGURE

    @pytest.mark.parametrize("arguments,target", [
        (["build", "Core"], "Core"), (["test", "CoreTests"], "CoreTests"),
        (["clean"], "clean"), (["rebuild", "Core"], "clean"), (["recover"], "Core"),
    ])
    def test_legacy_graph_is_upgraded_before_ninja(self, tmp_path, arguments, target):
        preset = self.make_preset()
        context = build_context.BuildContext(
            request_fixtures.parse_build_request(arguments), models.LocalConfig(), self.make_profile(),
            {"debug": preset}, preset, "windows", cmake="cmake", jobs=4, environment={},
        )
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        (tmp_path / "CMakeCache.txt").write_text("CMAKE_MAKE_PROGRAM:FILEPATH=ninja\n")
        (tmp_path / "build.ninja").touch()
        with (
            mock.patch.object(build_core, "preset_build_directory", return_value=tmp_path),
            mock.patch.object(build_core, "prepare_configure_dependencies"),
            mock.patch.object(build_core, "resolve_configured_selection", return_value=selection("CoreTests")),
            mock.patch.object(build_core, "run_command") as run,
        ):
            override = target if arguments[0] == "recover" else None
            build_core.perform_action(context, output, target_override=override)
        commands = [call.args[0] for call in run.call_args_list]
        assert commands[0] == ["cmake", "--preset", "debug"]
        assert commands[1][:5] == ["cmake", "--build", str(tmp_path), "--target", target]

    def test_graph_version_requires_exact_match_and_completed_generation(self, tmp_path):
        cache = tmp_path / "CMakeCache.txt"
        graph = tmp_path / "build.ninja"
        version = build_core.BUILD_RULES_VERSION
        cache.write_text(f"DURIN_BUILD_RULES_VERSION:INTERNAL={version}0\n")
        graph.touch()
        assert build_core.build_tree_state(cache) is build_core.BuildTreeState.NEEDS_CONFIGURE
        cache.write_text(f"DURIN_BUILD_RULES_VERSION:INTERNAL={version}\n")
        os.utime(graph, (1, 1))
        assert build_core.build_tree_state(cache) is build_core.BuildTreeState.NEEDS_CONFIGURE
        graph.touch()
        assert build_core.build_tree_state(cache) is build_core.BuildTreeState.CURRENT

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
        rules.write_text('msvc_deps_prefix = 娉ㄦ剰: 鍖呭惈鏂囦欢:  \n', encoding='utf-8')
        assert not build_core.ninja_uses_english_msvc_prefix(build_directory)
        rules.write_text('msvc_deps_prefix = Note: including file:  \n', encoding='utf-8')
        assert build_core.ninja_uses_english_msvc_prefix(build_directory)
