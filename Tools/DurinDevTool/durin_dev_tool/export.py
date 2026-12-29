"""Locate the installed export component and forward the user's options."""

import json

from . import export_client
from .errors import DevToolError


def run(namespace, *, repository_context, stdout, stderr, **_kwargs):
    _, worker, request = export_client.prepare(namespace, repository_context)
    try:
        component = json.loads((worker.parent / "ExportComponent.json").read_text(encoding="utf-8"))
        if component.get("SchemaVersion") != 2 or "EngineBuild" in component:
            raise ValueError("Rebuild or rebundle the export component.")
        request.update(EngineRoot=str((worker.parent / component["EngineRoot"]).resolve()),
                       BackendMetadata=str((worker.parent / component["BackendMetadata"]).resolve()),
                       Platform=component["Platform"], Backend=component["DefaultBackend"])
    except (OSError, ValueError, TypeError, KeyError) as exc:
        raise DevToolError(f"Missing or invalid export component; build ExportComponent: {exc}") from exc
    request.update(Operation="export", Configuration=namespace.configuration,
                   Build=namespace.build, Cook=namespace.cook, Verify=namespace.verify,
                   Archive=namespace.archive, Preview=namespace.preview)
    return export_client.execute(worker, request, namespace.output_format, stdout, stderr)
