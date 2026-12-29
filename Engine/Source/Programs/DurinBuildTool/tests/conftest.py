import shutil
import sys

import pytest

from build_probe import TOOL

sys.path.insert(0, str(TOOL))
from durin_build_tool.cli import main


@pytest.fixture
def ninja_workspace(tmp_path):
    if not shutil.which("cmake") or not shutil.which("ninja"):
        pytest.skip("Requires CMake and Ninja")
    return tmp_path / "workspace with spaces", tmp_path / "build tree"


@pytest.fixture
def dbt(tmp_path, monkeypatch, capsys):
    """Exercise the CLI in-process for record and graph cases."""
    monkeypatch.chdir(tmp_path)

    def run(*args, expected=0):
        status = main(list(args))
        output = capsys.readouterr()
        assert status == expected, output.err
        if expected:
            assert not output.out
            return output.err
        return output.out

    return run
