"""Development bundle for the checkout's existing macOS editor."""

from __future__ import annotations

import hashlib
import os
import plistlib
import tempfile
from pathlib import Path

from .errors import BuildToolError


def prepare_editor_bundle(root: Path, executable: Path) -> Path:
    checkout = root.resolve()
    key = hashlib.sha256(os.fsencode(checkout)).hexdigest()[:16]
    bundle = executable.parent / f"DurinEditor-{key}.app"
    name = f"DurinEditor ({checkout.name})"
    metadata = plistlib.dumps({
        "CFBundleDisplayName": name,
        "CFBundleExecutable": executable.name,
        "CFBundleIdentifier": f"org.durin.editor.{key}",
        "CFBundleName": name,
        "CFBundlePackageType": "APPL",
        "CFBundleVersion": "1",
        "NSHighResolutionCapable": True,
    })
    entry = Path("Contents/MacOS") / executable.name
    info = Path("Contents/Info.plist")
    try:
        # Publish a complete bundle under the checkout lock. The relative link
        # follows relinks while Core's realpath keeps LaunchDir beside the modules.
        if not bundle.exists():
            with tempfile.TemporaryDirectory(dir=executable.parent) as staging:
                candidate = Path(staging) / bundle.name
                (candidate / entry).parent.mkdir(parents=True)
                (candidate / info).write_bytes(metadata)
                (candidate / entry).symlink_to(Path("../../..") / executable.name)
                candidate.rename(bundle)
        if (bundle / info).read_bytes() != metadata or not (bundle / entry).samefile(executable):
            raise BuildToolError(f'Unexpected editor bundle contents at "{bundle}". Move it aside and rerun DevTool run.')
    except OSError as exc:
        raise BuildToolError(f'Could not prepare macOS editor bundle "{bundle}": {exc}') from exc
    return bundle / entry
