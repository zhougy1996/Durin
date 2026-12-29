import pytest
import io
import os
import threading
from unittest import mock
from durin_dev_tool.build import errors, models
from durin_dev_tool.build import process as build_process
from durin_dev_tool.build.output import BuildOutput


class TestCore:
    @pytest.mark.parametrize('mode, terminal, agent, heartbeat', [
        (models.OutputMode.AUTO, False, False, True),
        (models.OutputMode.COMPACT, True, False, True),
        (models.OutputMode.PROGRESS, False, False, True),
        (models.OutputMode.PROGRESS, True, False, False),
        (models.OutputMode.FULL, False, False, False),
        (models.OutputMode.FULL, False, True, True),
    ])
    def test_heartbeat_and_log_visibility_during_command(
        self, tmp_path, mode, terminal, agent, heartbeat
    ) -> None:
        stdout = io.StringIO()
        output = BuildOutput(color="never", output_mode=mode, force_terminal=terminal,
                             stdout=stdout, stderr=io.StringIO())
        log_path = tmp_path / 'command.log'
        drained = threading.Event()
        release_reader = threading.Event()

        class ChildOutput(io.StringIO):
            def __iter__(self):
                yield '\x1b[32m[12/80] Building CXX object sample.cpp\x1b[0m\n'
                yield 'routine diagnostic\n'
                drained.set()
                assert release_reader.wait(5)

        process = mock.Mock(stdout=ChildOutput())
        waits = 0

        def launch(*args, **kwargs):
            assert (str(log_path) in stdout.getvalue()) == output.compact
            return process

        def wait(timeout):
            nonlocal waits
            assert timeout == 30.0
            try:
                assert drained.wait(5)
                # The reader still has the log open: it must already be readable.
                assert 'routine diagnostic' in log_path.read_text(encoding='utf-8')
                waits += 1
                if waits == 1:
                    raise build_process.subprocess.TimeoutExpired('cmake', timeout)
                return 0
            finally:
                release_reader.set()

        process.wait.side_effect = wait
        with mock.patch.object(build_process, 'command_log_path', return_value=log_path), \
             mock.patch.object(build_process.subprocess, 'Popen', side_effect=launch):
            build_process.run_command(['cmake', '--build', '.'], environment={}, output=output,
                                      show_heartbeat=agent, cwd=tmp_path, state_directory=tmp_path)
        rendered = stdout.getvalue()
        assert ('still running' in rendered) == heartbeat
        if heartbeat:
            assert 's elapsed). Latest progress: [12/80] Building CXX object sample.cpp' in rendered
        if output.compact:
            assert 'routine diagnostic' not in rendered
            assert rendered.count(str(log_path)) == 1

    def test_silent_compact_command_still_emits_heartbeat(self, tmp_path) -> None:
        stdout = io.StringIO()
        output = BuildOutput(color="never", stdout=stdout, stderr=io.StringIO())
        process = mock.Mock(stdout=io.StringIO())
        process.wait.side_effect = [build_process.subprocess.TimeoutExpired('cmake', 30), 0]
        with mock.patch.object(build_process.subprocess, 'Popen', return_value=process):
            build_process.run_command(['cmake'], environment={}, output=output,
                                      cwd=tmp_path, state_directory=tmp_path)
        assert 'still running' in stdout.getvalue()
        assert 'Latest progress' not in stdout.getvalue()

    @pytest.mark.parametrize("failure, error, message", [
        (KeyboardInterrupt(), errors.BuildToolInterruptedError, None),
        (build_process.subprocess.TimeoutExpired("CoreTests", 0), errors.BuildToolError, "timed out"),
    ])
    def test_interrupted_command_terminates_process_tree(self, tmp_path, failure, error, message):
        process = mock.Mock(stdout=io.StringIO())
        process.wait.side_effect = failure
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        with (
            mock.patch.object(build_process.subprocess, "Popen", return_value=process),
            mock.patch.object(build_process, "terminate_process_tree") as terminate,
            pytest.raises(error, match=message),
        ):
            build_process.run_command(["CoreTests"], environment={}, output=output, timeout_seconds=1,
                                      cwd=tmp_path, state_directory=tmp_path)
        assert terminate.call_args.args[0] is process

    @pytest.mark.skipif(os.name != "nt", reason="Windows process priority")
    @pytest.mark.parametrize("compiling", [False, True])
    def test_only_compilers_use_below_normal_priority(self, tmp_path, compiling):
        process = mock.Mock(stdout=io.StringIO())
        process.wait.return_value = 0
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        with mock.patch.object(build_process.subprocess, "Popen", return_value=process) as popen:
            build_process.run_command(["cmake"], environment={}, output=output, compiling=compiling,
                                      cwd=tmp_path, state_directory=tmp_path)
        flags = popen.call_args.kwargs["creationflags"]
        assert flags & build_process.subprocess.CREATE_NEW_PROCESS_GROUP
        assert bool(flags & build_process.subprocess.BELOW_NORMAL_PRIORITY_CLASS) == compiling

    def test_unavailable_command_log_prevents_child_launch(self, tmp_path):
        unavailable = tmp_path / "unavailable"
        unavailable.touch()
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        child = [os.sys.executable, "-c", "open('started', 'w').close()"]
        with pytest.raises(errors.BuildToolError, match="Could not capture command output") as raised:
            build_process.run_command(child, environment=os.environ, output=output,
                                      cwd=tmp_path, state_directory=unavailable)
        assert not (tmp_path / "started").exists()
        assert str(unavailable) in str(raised.value)

    def test_compact_command_output_is_logged_and_failure_is_summarized(self, tmp_path):
        stdout = io.StringIO()
        output = BuildOutput(color="never", output_mode=models.OutputMode.COMPACT, stdout=stdout, stderr=io.StringIO())
        script = "print('noise'); print('source.cpp(9): error C1000: failed'); raise SystemExit(1)"
        with pytest.raises(errors.BuildToolError) as raised:
            build_process.run_command([os.sys.executable, "-c", script], environment=os.environ,
                                      output=output, cwd=tmp_path, state_directory=tmp_path)
        assert "noise" in raised.value.log_path.read_text(encoding="utf-8").splitlines()
        assert "\nnoise\n" not in stdout.getvalue()
        assert "error C1000" in raised.value.output_excerpt

    @pytest.mark.parametrize("mode", [models.OutputMode.FULL, models.OutputMode.COMPACT])
    def test_command_logs_output_and_preserves_test_summary(self, tmp_path, mode):
        stdout = io.StringIO()
        output = BuildOutput(color="never", output_mode=mode, stdout=stdout, stderr=io.StringIO())
        script = ("print('routine output'); print('[==========] 122 tests from 25 test suites ran. (100 ms total)'); "
                  "print('[  PASSED  ] 122 tests.')")
        build_process.run_command([os.sys.executable, "-c", script], environment=os.environ,
                                  output=output, cwd=tmp_path, state_directory=tmp_path)
        assert any("routine output" in path.read_text(encoding="utf-8").splitlines() for path in tmp_path.rglob("*.log"))
        lines = stdout.getvalue().splitlines()
        assert ("routine output" in lines) == (mode == models.OutputMode.FULL)
        assert any(line.startswith("[==========] 122 tests from 25 test suites ran") for line in lines)
        assert "[  PASSED  ] 122 tests." in lines
