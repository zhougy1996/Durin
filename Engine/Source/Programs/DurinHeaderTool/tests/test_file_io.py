import os
import sys
from pathlib import Path
from unittest import mock

import pytest


ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from durin_header_tool import io as utils


class TestAtomicFile:
    def test_generate_file_replaces_content_and_skips_unchanged_write(self, tmp_path):
        output_path = tmp_path / "generated.txt"
        utils.generate_file(output_path, "first")
        first_mtime = output_path.stat().st_mtime_ns

        utils.generate_file(output_path, "first")
        assert output_path.stat().st_mtime_ns == first_mtime

        utils.generate_file(output_path, "second")
        assert output_path.read_text(encoding="utf-8") == "second"
        assert list(output_path.parent.glob(f".{output_path.name}.*.tmp")) == []

    def test_invalid_utf8_output_is_replaced(self, tmp_path):
        output_path = tmp_path / "generated.txt"
        output_path.write_bytes(b"\xff\xfe")

        utils.generate_file(output_path, "recovered")

        assert output_path.read_text(encoding="utf-8") == "recovered"

    @pytest.mark.parametrize("newline", ["\n", "\r\n"])
    def test_published_bytes_match_host_text_output(self, tmp_path, monkeypatch, newline):
        monkeypatch.setattr(os, "linesep", newline)
        path = tmp_path / "generated.txt"
        content = "caf\u00e9\n\nend\n"
        expected = content.replace("\n", newline).encode("utf-8")
        assert utils.generate_file(path, content) == expected == path.read_bytes()

        other = "\n" if newline == "\r\n" else "\r\n"
        retained = content.replace("\n", other).encode("utf-8")
        path.write_bytes(retained)
        timestamp = path.stat().st_mtime_ns
        with mock.patch("os.replace") as replace:
            assert utils.generate_file(path, content) == retained == path.read_bytes()
            replace.assert_not_called()
        assert path.stat().st_mtime_ns == timestamp
        assert utils.generate_file(path, content, compare=False) == expected == path.read_bytes()

    @pytest.mark.parametrize("operation", ["fsync", "replace"])
    def test_failed_publication_preserves_existing_file(self, tmp_path, operation):
        path = tmp_path / "generated.txt"
        path.write_bytes(b"previous")
        with mock.patch.object(os, operation, side_effect=OSError("interrupted")):
            with pytest.raises(OSError, match="interrupted"):
                utils.generate_file(path, "replacement")
        assert path.read_bytes() == b"previous"
        assert list(tmp_path.iterdir()) == [path]
