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
