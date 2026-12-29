import hashlib
import io
import os
import zipfile
from concurrent.futures import ThreadPoolExecutor
from unittest import mock

import pytest

from durin_dev_tool import ninja
from durin_dev_tool.errors import DevToolError

pytestmark = pytest.mark.skipif(os.name != "nt", reason="Windows managed tool cache")


@pytest.fixture
def package(tmp_path, monkeypatch):
    monkeypatch.setenv("USERPROFILE", str(tmp_path))
    content = io.BytesIO()
    with zipfile.ZipFile(content, "w") as archive:
        archive.writestr("ninja.exe", b"verified")
    data = content.getvalue()
    monkeypatch.setattr(ninja, "ARCHIVE_SHA256", hashlib.sha256(data).hexdigest())
    monkeypatch.setattr(ninja, "EXE_SHA256", hashlib.sha256(b"verified").hexdigest())
    return data


def test_concurrent_install_and_offline_reuse(package):
    path = ninja.windows_path()
    with mock.patch.object(ninja.urllib.request, "urlopen", return_value=io.BytesIO(package)) as download:
        with ThreadPoolExecutor(max_workers=2) as pool:
            list(pool.map(ninja.ensure_installed, [path, ninja.windows_path()]))
        ninja.ensure_installed(path)
        download.assert_called_once()
    assert path.read_bytes() == b"verified"


@pytest.mark.parametrize("digest", ["ARCHIVE_SHA256", "EXE_SHA256"])
def test_failed_repair_preserves_cache_and_allows_retry(package, monkeypatch, digest):
    path = ninja.windows_path()
    path.parent.mkdir(parents=True)
    path.write_bytes(b"damaged")
    with mock.patch.object(ninja.urllib.request, "urlopen", side_effect=lambda *a, **kw: io.BytesIO(package)):
        with monkeypatch.context() as patch:
            patch.setattr(ninja, digest, "wrong")
            with pytest.raises(DevToolError, match="checksum mismatch"):
                ninja.ensure_installed(path)
        assert path.read_bytes() == b"damaged"
        ninja.ensure_installed(path)
    assert path.read_bytes() == b"verified"
