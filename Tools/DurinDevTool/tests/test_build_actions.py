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
from durin_dev_tool.build.requests import BuildRequest, ConfigureRequest, NativeTestRequest
from durin_dev_tool.build import core as build_core
from durin_dev_tool.build import native_test_registry, operations, recovery, request_validation
from durin_dev_tool.build import runtime as build_runtime
from durin_dev_tool.build.output import BuildOutput
from durin_dev_tool.build import config_io, settings, toolchain_context
from durin_dev_tool.context import RepositoryContext


def selection(*names):
    return tuple(SimpleNamespace(name=name, kind="ordinary", ordinary=True) for name in names)


@pytest.fixture
def output():
    return BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())


def action_context(request, *, cmake="cmake", jobs=4, repository=None):
    preset = request_fixtures.make_preset()
    return build_context.BuildContext(
        request, models.LocalConfig(), request_fixtures.make_profile(), {"debug": preset},
        preset, "windows", cmake=cmake, jobs=jobs, environment={"PATH": "cached"}, repository=repository,
    )


@pytest.fixture
def cmake_run(tmp_path):
    with (
        mock.patch.object(build_core, "preset_build_directory", return_value=tmp_path),
        mock.patch.object(build_core, "prepare_configure_dependencies"),
        mock.patch.object(build_core, "require_english_msvc_ninja_prefix"),
        mock.patch.object(build_core, "run_command") as run,
    ):
        yield run


class TestCore:

    @pytest.mark.parametrize("present", [True, False])
    def test_status_checks_tool_paths_without_running_setup(self, tmp_path, present, monkeypatch, output):
        monkeypatch.setattr(operations, "slot_usage", lambda _: None)
        monkeypatch.delenv(settings.JOBS_ENV_VAR, raising=False)
        script = tmp_path / "VsDevCmd.bat"
        cmake = tmp_path / "cmake.exe"
        if present:
            script.touch()
            cmake.touch()
        request = request_fixtures.parse_build_request(["status", "--cmake", str(cmake)])
        config = models.LocalConfig(environment_setup=models.EnvironmentSetup(str(script)))
        profile = replace(request_fixtures.make_profile(), environment_provider=models.EnvironmentProvider.VISUAL_STUDIO)
        preset = request_fixtures.make_preset()
        context = build_context.BuildContext(request, config, profile, {"debug": preset}, preset, "windows")
        operations.show_status(output, context)
        report = output.console.file.getvalue()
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
    def test_status_reports_scheduling_without_toolchain(self, monkeypatch, tmp_path, args, env, configured, jobs, state, output):
        usage = mock.Mock(return_value=build_core.jobserver.SlotUsage(1, 4))
        monkeypatch.setattr(operations, "slot_usage", usage)
        monkeypatch.setenv(settings.JOBS_ENV_VAR, env)
        monkeypatch.setattr(os, "cpu_count", lambda: 8)
        path = tmp_path / "ninja.exe"
        monkeypatch.setattr(operations.ninja, "windows_path", lambda: path)
        request = request_fixtures.parse_build_request(["status", *args])
        preset = request_fixtures.make_preset()
        context = build_context.BuildContext(request, models.LocalConfig(jobs=configured), request_fixtures.make_profile(),
            {"debug": preset}, preset, "windows")
        operations.show_status(output, context)
        report = output.console.file.getvalue()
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
        request = NativeTestRequest(targets=("CoreTests",))
        with pytest.raises(errors.BuildToolError, match='does not enable BUILD_TESTING'):
            request_validation.validate_request(request, request_fixtures.make_preset(testing='OFF'))

    @pytest.mark.parametrize("kind", ["ordinary", "qualification", "characterization"])
    def test_single_target_uses_ctest_for_filtering_and_junit(self, tmp_path, kind, output):
        context = action_context(NativeTestRequest(
            targets=("CoreTests",), test_filter="Suite.Case", test_report=tmp_path / "results.xml",
        ))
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

    def test_all_native_tests_use_target_ctest_registration_and_report_mode(self, tmp_path, output):
        cmake = "C:/Tools/CMake/bin/cmake.exe"
        request = NativeTestRequest(targets=("ALL",), test_report=Path("Build/results.xml"))
        context = action_context(request, cmake=cmake, repository=RepositoryContext.load().at_root(tmp_path))
        build_directory = tmp_path / "Build/debug"
        with mock.patch.object(build_runtime, "run_command") as run:
            build_runtime.run_native_tests(context, output, selection("CoreTests"))
        command = run.call_args.args[0]
        assert command[0] == str(Path(cmake).with_name('ctest.exe'))
        assert command[command.index('--test-dir') + 1] == str(build_directory)
        assert '--output-on-failure' in command and '--no-tests=error' in command
        assert '^native-test-target$' in command and '^kind-ordinary$' in command
        assert command[command.index('--output-junit') + 1] == str(tmp_path / 'Build/results.xml')
        assert run.call_args.kwargs['environment']['PATH'] == 'cached'

    @pytest.mark.parametrize("workers", [None, 1, 7])
    def test_selected_set_uses_direct_ctest_registrations_and_report_path(self, workers, tmp_path, output):
        request = NativeTestRequest(targets=("@viewport",), test_report=True, test_parallel_jobs=workers)
        context = action_context(request, repository=RepositoryContext.load().at_root(tmp_path))
        with mock.patch.object(build_runtime, "run_command") as run:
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

    def test_explicit_batch_builds_once_and_selects_whole_targets_or_characterization_cases(self, cmake_run, output):
        request = NativeTestRequest(targets=("FirstTests", "GpuTests", "ProbeTests"), test_parallel_jobs=2)
        context = action_context(request)
        registry = mock.Mock()
        registry.target.side_effect = lambda name: SimpleNamespace(name=name) if name != "Missing" else None
        with (
            mock.patch.object(native_test_registry, "load_native_test_registry", return_value=registry),
            mock.patch.object(build_core, "build_tree_state", return_value=build_core.BuildTreeState.CURRENT),
            mock.patch.object(build_runtime, "run_command") as run,
        ):
            resolved = build_core.perform_action(context, output)
            build_runtime.run_native_tests(context, output, resolved)

            def target_builds():
                return [call.args[0][3:] for call in cmake_run.call_args_list
                        if '--build' in call.args[0] and 'build.ninja' not in call.args[0]]

            assert target_builds() == [
                ["--target", "FirstTests", "GpuTests", "ProbeTests", "-j", "4"]
            ]
            run.assert_called_once()
            assert run.call_args.args[0][5:11] == [
                "-j", "2", "-L", "^(FirstTests|GpuTests|ProbeTests)$",
                "-L", "^(native-test-target|kind-characterization)$"]
            cmake_run.reset_mock()
            context.request = replace(request, targets=("FirstTests", "Missing"))
            with pytest.raises(errors.BuildToolError, match="Missing"):
                build_core.perform_action(context, output)
            assert not target_builds()

    def test_selected_set_builds_only_resolved_cmake_targets(self, tmp_path, output, cmake_run):
        context = action_context(NativeTestRequest(targets=("@viewport",)))
        marker = tmp_path / 'interrupted.json'
        resolved = selection("MonaViewportTests", "ViewportTests")
        with mock.patch.object(build_core, "resolve_configured_selection", return_value=resolved):
            build_core.perform_action(context, output, marker_file=marker)
        assert recovery.recoverable_target(marker) == "MonaViewportTests;ViewportTests"
        assert cmake_run.call_args.args[0] == [
            "cmake", "--build", str(tmp_path), "--target", "MonaViewportTests", "ViewportTests", "-j", "4",
        ]

    @pytest.mark.parametrize("case_filter", ["", "Suite.*:Other.Case-Suite.Slow?"])
    @pytest.mark.parametrize("workers,expected", [(None, 12), (1, 1), (4, 4)])
    def test_parallel_cases_select_all_or_google_test_globs(self, case_filter, workers, expected, output):
        request = NativeTestRequest(targets=("MaterialCompilerTests",), test_isolate=True,
                                    test_parallel_jobs=workers, test_filter=case_filter)
        context = action_context(request, jobs=12)
        request_validation.validate_request(request, context.preset)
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
        request = NativeTestRequest(targets=("all",), test_filter="Core.*")
        with pytest.raises(errors.BuildToolError, match='named test target'):
            request_validation.validate_request(request, request_fixtures.make_preset())

    @pytest.mark.parametrize("kind", ["qualification", "characterization"])
    def test_special_target_rejects_isolation_before_build(self, kind):
        request = NativeTestRequest(targets=("SpecialTests",), test_isolate=True)
        registry = mock.Mock()
        registry.target.return_value = SimpleNamespace(name="SpecialTests", kind=kind, ordinary=False)
        with mock.patch.object(native_test_registry, "load_native_test_registry", return_value=registry):
            with pytest.raises(errors.BuildToolError, match="ordinary target"):
                native_test_registry.resolve_configured_selection(SimpleNamespace(request=request))

    @pytest.mark.skipif(os.name != "nt", reason="Windows managed tool cache")
    def test_managed_ninja_builds_a_new_preset(self, tmp_path, monkeypatch, output):
        if not build_core.ninja.windows_path().is_file():
            pytest.skip("Managed Ninja not installed")
        monkeypatch.setattr(build_core.jobserver, "_NAME", f"Durin.Test.{uuid4().hex}")
        monkeypatch.setattr(build_core.jobserver, "_WAIT_LIMIT", 5)
        monkeypatch.delenv(settings.JOBS_ENV_VAR, raising=False)
        monkeypatch.setattr(os, "cpu_count", lambda: 4)
        preset = request_fixtures.make_preset()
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
        request = BuildRequest(target="Probe")
        config = config_io.load_local_config(settings.default_build_paths().local_config_file)
        context = build_context.BuildContext(
            request, replace(config, jobs=0, environment_setup=models.EnvironmentSetup()), request_fixtures.make_profile(),
            {"debug": preset}, preset, "windows", repository=RepositoryContext.load().at_root(tmp_path))
        toolchain_context.prepare_toolchain_context(context)
        monkeypatch.setattr(build_core, "prepare_configure_dependencies", lambda *_: None)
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

    def test_managed_ninja_requires_explicit_migration(self, tmp_path, output, cmake_run):
        path = tmp_path / "shared tools" / "ninja.exe"
        context = action_context(ConfigureRequest())
        context.managed_ninja = path
        cache = tmp_path / "CMakeCache.txt"
        old = "CMAKE_MAKE_PROGRAM:FILEPATH=C:/VS/ninja.exe"
        cache.write_text(old)
        with mock.patch.object(build_core.ninja, "ensure_installed") as install:
            with pytest.raises(errors.BuildToolError, match="Cached Ninja") as error:
                build_core.perform_action(context, output)
            assert "--fresh --preset debug" in error.value.recovery
            assert cache.read_text() == old
            install.assert_not_called()
            cmake_run.assert_not_called()
            context.request = replace(context.request, fresh=True)
            build_core.perform_action(context, output)
            assert install.called
            command = cmake_run.call_args.args[0]
            assert {"--fresh", f"-DCMAKE_MAKE_PROGRAM:FILEPATH={path.as_posix()}"} <= set(command)
            context.request = replace(context.request, defines=("CMAKE_MAKE_PROGRAM:FILEPATH=other",))
            with pytest.raises(errors.BuildToolError, match="manages"):
                build_core.perform_action(context, output)

    @pytest.mark.parametrize("fresh, broken_cache, expected_fresh", [
        (False, False, False), (True, False, True), (False, True, True),
    ])
    def test_configure_options(self, tmp_path, fresh, broken_cache, expected_fresh, output, cmake_run):
        if broken_cache:
            (tmp_path / "CMakeCache.txt").write_text("CMAKE_MAKE_PROGRAM:FILEPATH=CMAKE_MAKE_PROGRAM-NOTFOUND\n")
        defines = ("DURIN_ENABLE_APPLICATION_TESTS=ON", "DURIN_DHT_WORKERS=4")
        build_core.perform_action(action_context(ConfigureRequest(fresh=fresh, defines=defines)), output)
        command = cmake_run.call_args.args[0]
        assert ("--fresh" in command) == expected_fresh
        assert command[command.index("--preset") + 1] == "debug"
        assert all(f"-D{define}" in command for define in defines)

    def test_all_native_tests_build_the_explicit_aggregate_target(self, tmp_path, output, cmake_run):
        context = action_context(NativeTestRequest(targets=("ALL",)))
        with mock.patch.object(build_core, "resolve_configured_selection", return_value=selection("CoreTests")):
            build_core.perform_action(context, output)
        command = cmake_run.call_args.args[0]
        assert command[command.index("--target") + 1] == "DurinNativeTests"

    @pytest.mark.parametrize("arguments,target", [
        (["build", "Core"], "Core"), (["test", "CoreTests"], "CoreTests"),
        (["clean"], "clean"), (["rebuild", "Core"], "clean"), (["recover"], "Core"),
    ])
    def test_legacy_graph_is_upgraded_before_ninja(self, tmp_path, arguments, target, output, cmake_run):
        context = action_context(request_fixtures.parse_build_request(arguments))
        (tmp_path / "CMakeCache.txt").write_text("CMAKE_MAKE_PROGRAM:FILEPATH=ninja\n")
        (tmp_path / "build.ninja").touch()
        with mock.patch.object(build_core, "resolve_configured_selection", return_value=selection("CoreTests")):
            override = target if arguments[0] == "recover" else None
            build_core.perform_action(context, output, target_override=override)
        commands = [call.args[0] for call in cmake_run.call_args_list]
        assert "--preset" in commands[0] and "--fresh" not in commands[0]
        assert {"--build", str(tmp_path), "--target", target} <= set(commands[1])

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

    def test_build_fresh_configures_cache_without_ninja_graph(self, tmp_path, output, cmake_run):
        (tmp_path / "CMakeCache.txt").write_text("CMAKE_MAKE_PROGRAM:FILEPATH=ninja\n")
        build_core.perform_action(action_context(BuildRequest(target="all")), output)
        configure, build = (call.args[0] for call in cmake_run.call_args_list)
        assert "--fresh" in configure
        assert {"--build", str(tmp_path), "--target", "all"} <= set(build)

    def test_ninja_msvc_prefix_requires_english(self, tmp_path):
        build_directory = tmp_path
        rules = build_directory / 'CMakeFiles' / 'rules.ninja'
        rules.parent.mkdir()
        rules.write_text('msvc_deps_prefix = 娉ㄦ剰: 鍖呭惈鏂囦欢:  \n', encoding='utf-8')
        assert not build_core.ninja_uses_english_msvc_prefix(build_directory)
        rules.write_text('msvc_deps_prefix = Note: including file:  \n', encoding='utf-8')
        assert build_core.ninja_uses_english_msvc_prefix(build_directory)
