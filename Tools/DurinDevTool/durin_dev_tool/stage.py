"""Forward source staging inputs to GameExport."""

from . import export_client
from .game_targets import backend_path, game_configuration


def run(namespace, *, repository_context, stdout, stderr, **_kwargs):
    host, worker, request = export_client.prepare(namespace, repository_context)
    request.update(Operation="preview" if namespace.preview else "stage",
                   EngineRoot=str(repository_context.root / "Engine"), Backend="source",
                   BackendMetadata=str(backend_path(host)), AllowedPresets=host.profile.presets,
                   Build="reuse", Cook="reuse", Verify=False, Archive=False)
    if namespace.game_preset:
        request["Preset"] = namespace.game_preset
    else:
        request["Configuration"] = game_configuration(host, namespace.configuration)
    return export_client.execute(worker, request, namespace.output_format, stdout, stderr)
