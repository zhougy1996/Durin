import json
from unittest.mock import patch

import pytest

from CrashTool.artifacts import read_artifact
from CrashTool.incident import find_incident, parse_incident

IDENTITY = "00a0baf1-94bf-3ae9-85b6-3bef00123456"


@pytest.fixture
def context(tmp_path):
    path = tmp_path / "Game-CrashContext-v1.txt"
    path.write_text(f"""ProcessId=42
ExecutableImagePath=/Volumes/Drive/Game
ExecutableUuid={IDENTITY}
ReasonKind=POSIXSignal
SignalName=SIGBUS
UtcTimestamp=20261226T155839.100Z
""")
    return read_artifact(path)


def sample(**changes):
    header = dict(bug_type="309", slice_uuid=IDENTITY)
    report = dict(pid=42, captureTime="2026-12-26 23:58:39.2000 +0800", procPath="/Volumes/VOLUME/*/Game",
                  exception=dict(signal="SIGBUS"), faultingThread=0,
                  threads=[dict(id=17, frames=[dict(imageIndex=0, imageOffset=8)])],
                  usedImages=[dict(name="Game", uuid=IDENTITY, base=4096, arch="arm64")])
    report.update(changes)
    return (json.dumps(header) + "\n" + json.dumps(report)).encode()


@pytest.mark.parametrize("changes", [
    dict(pid=41), dict(captureTime="2026-12-26 23:57:39.2000 +0800"),
    dict(procPath="/wrong/Game"), dict(exception=dict(signal="SIGABRT")),
    dict(faultingThread=-1), dict(threads=[dict(frames=[dict(imageIndex=-1, imageOffset=0)])]),
    dict(usedImages=[dict(name="Game", uuid="wrong", base=0)]),
])
def test_reject_unrelated_or_invalid(context, changes):
    with pytest.raises(ValueError):
        parse_incident(sample(**changes), context)


def test_retry_and_reuse_retained_report(context, tmp_path):
    file = tmp_path / "Game-1.ips"
    file.write_bytes(b"partial")
    with patch("CrashTool.incident.time.sleep", side_effect=lambda _: file.write_bytes(sample())):
        assert find_incident(context, None, 2, (tmp_path,))["pid"] == 42
    assert file.read_bytes() == sample()
    assert find_incident(context, None, 0, ())["pid"] == 42


def test_ambiguity_and_explicit_selection(context, tmp_path):
    one = tmp_path / "Game-1.ips"
    one.write_bytes(sample())
    (tmp_path / "Game-2.ips").write_bytes(sample(incident="other"))
    with pytest.raises(ValueError, match="ambiguous"):
        find_incident(context, None, 0, (tmp_path,))
    assert find_incident(context, one, 0)["pid"] == 42
    one.write_bytes(sample(pid=55))
    with pytest.raises(ValueError, match="PID"):
        find_incident(context, one, 0)


def test_atos_uses_image_slide_and_preserves_offset(context, tmp_path):
    from CrashTool.analysis import analyze_crash

    dwarf = tmp_path / IDENTITY / "Original.dSYM/Contents/Resources/DWARF/Original"
    dwarf.parent.mkdir(parents=True)
    dwarf.touch()
    report = tmp_path / "input.ips"
    report.write_bytes(sample())
    with patch("CrashTool.macos.identities", return_value={(IDENTITY, "arm64")}), \
            patch("CrashTool.macos.subprocess.run") as run:
        run.return_value.stdout = "Fault() (in Original) (My File.cpp:47)\n"
        result = analyze_crash(context, tmp_path, report=report, log_directory=tmp_path)
    assert run.call_args.args[0][-3:] == ["-l", "0x1000", "0x1008"]
    assert result.exit_code == 0 and result.faulting_thread == 17
    data = json.loads(result.log_path.with_suffix(".json").read_text())
    assert data["threads"][0]["frames"][0] == dict(index=0, function="Fault()", module=0, offset=8,
                                                  file="My File.cpp", line=47)


@pytest.mark.parametrize("identity", [("wrong", "arm64"), (IDENTITY, "x86_64")])
def test_mismatched_dwarf_cannot_claim_source(context, tmp_path, identity):
    from CrashTool.analysis import analyze_crash

    dwarf = tmp_path / "Game.dSYM/Contents/Resources/DWARF/Game"
    dwarf.parent.mkdir(parents=True)
    dwarf.touch()
    report = tmp_path / "input.ips"
    report.write_bytes(sample())
    with patch("CrashTool.macos.identities", return_value={identity}), \
            patch("CrashTool.macos.subprocess.run", side_effect=AssertionError):
        result = analyze_crash(context, tmp_path, report=report, log_directory=tmp_path)
    assert result.exit_code != 0
    text = result.log_path.read_text()
    assert "mismatch" in text and "Game+0x8" in text


def test_missing_tools_keep_thread_and_module(context, tmp_path):
    from CrashTool.analysis import analyze_crash

    dwarf = tmp_path / "Game.dSYM/Contents/Resources/DWARF/Game"
    dwarf.parent.mkdir(parents=True)
    dwarf.touch()
    report = tmp_path / "input.ips"
    report.write_bytes(sample())
    with patch("CrashTool.macos.identities", side_effect=FileNotFoundError("xcrun")):
        result = analyze_crash(context, tmp_path, report=report, log_directory=tmp_path)
    assert result.exit_code != 0
    assert "xcrun" in result.log_path.read_text() and result.faulting_thread == 17


@pytest.mark.parametrize("function, expected", [("Caller", 209), ("Other", None)])
def test_arm64_line_zero_only_recovers_same_function_caller(context, tmp_path, function, expected):
    from CrashTool.analysis import analyze_crash

    dwarf = tmp_path / "Game.dSYM/Contents/Resources/DWARF/Game"
    dwarf.parent.mkdir(parents=True)
    dwarf.touch()
    report = tmp_path / "input.ips"
    frames = [dict(imageIndex=0, imageOffset=offset) for offset in (8, 32)]
    report.write_bytes(sample(threads=[dict(id=17, frames=frames)]))
    with patch("CrashTool.macos.identities", return_value={(IDENTITY, "arm64")}), \
            patch("CrashTool.macos.subprocess.run") as run:
        run.return_value.stdout = ("Leaf (in Game) (Test.cpp:0)\nCaller (in Game) (Game.cpp:0)\n"
                                   f"{function} (in Game) (Game.cpp:209)\n")
        result = analyze_crash(context, tmp_path, report=report, log_directory=tmp_path)
    assert run.call_args.args[0][-3:] == ["0x1008", "0x1020", "0x101c"]
    leaf, caller = json.loads(result.log_path.with_suffix(".json").read_text())["threads"][0]["frames"]
    assert "file" not in leaf and "callSiteOffset" not in leaf
    assert caller.get("line") == expected and caller["offset"] == 32
    assert caller.get("callSiteOffset") == (28 if expected else None)
    assert result.exit_code == (0 if expected else 1)
