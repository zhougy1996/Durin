import json
from pathlib import Path

import pytest
from jsonschema import validate

from durin_dev_tool.context import RepositoryContext
from durin_dev_tool.errors import DevToolError

from .asset_tool_fixtures import run_asset_tool


FIXTURE_ROOT = Path(__file__).resolve().parent / "fixtures"


def package(
    path: str,
    *,
    inspection: str = "Ready",
    compatibility: str = "Compatible",
    freshness: str = "Current",
    format_version: int = 9,
    code: str | None = None,
) -> dict[str, object]:
    findings = [] if code is None else [{
        "code": code,
        "objectPath": "",
        "classIdentity": "",
        "declaringType": "",
        "fieldName": "",
        "storedKind": "",
        "storedTypeSignature": "",
        "expectedKind": "",
        "expectedTypeSignature": "",
        "payloadSize": 0,
        "payloadOffset": 0,
        "diagnostic": f"{code} diagnostic",
    }]
    return {
        "packagePath": path,
        "physicalPath": f"C:/{path[1:]}.dasset",
        "formatVersion": format_version,
        "inspection": inspection,
        "compatibility": compatibility,
        "freshness": freshness,
        "fileSize": 10,
        "lastWriteTimeTicks": 20,
        "findings": findings,
        "canonicalizationEvidence": [],
        "deprecatedRouteEvidence": [],
    }


def report(*packages: dict[str, object]) -> str:
    return json.dumps({"schemaVersion": 3, "packages": list(packages)})


def with_canonicalization_evidence(value: dict[str, object]) -> dict[str, object]:
    value["canonicalizationEvidence"] = [{
        "storedIdentity": "Durin::OldAsset",
        "currentIdentity": "Durin::CurrentAsset",
        "kind": "Class",
        "location": "ObjectRecord",
        "logicalPath": "MainAsset",
    }]
    return value


def with_deprecated_route_evidence(value: dict[str, object]) -> dict[str, object]:
    value["deprecatedRouteEvidence"] = [{
        "objectPath": "/Game/Baseline.Baseline",
        "declaringType": "Durin::DExample",
        "storedFieldName": "OldValue",
        "deprecatedPropertyName": "OldValue_DEPRECATED",
    }]
    return value


def test_identity_audit_preserves_native_inventory() -> None:
    inventory = json.dumps({"schemaVersion": 1, "packages": [{
        "packagePath": "/Game/Example",
        "objects": [{"id": 1, "path": "Example"}],
        "references": [{"kind": "Hard", "target": "/Engine/Materials/ImportedSurface.ImportedSurface"}],
    }]})
    _, output = run_asset_tool(["asset", "identity-audit"], inventory)
    assert json.loads(output) == json.loads(inventory)


@pytest.mark.parametrize("command, selection, expected", [
    ("resave", ["/Game/Characters", "/Engine/Materials"], {"/Game/Characters", "/Engine/Materials"}),
    ("resave", ["--all", "--recompress-texture-sources"], {"--all", "--recompress-texture-sources"}),
    ("resave", ["/Plugins/Water/Surface", "--plugin-content", "Water"],
     {"/Plugins/Water/Surface", "--plugin-content=Water"}),
    ("material-template", ["/Game/Materials/Example"], {"/Game/Materials/Example"}),
    ("material-functions", [], set()),
    ("material-foundation", [], set()),
    ("material-rust", [], set()),
])
@pytest.mark.parametrize("dry_run", [False, True])
def test_asset_write_intent(command, selection, expected, dry_run):
    args = ["asset", command, *selection]
    if command == "resave":
        args.extend(["--format", "json"])
        expected = expected | {"--json"}
    if dry_run:
        args.append("--dry-run")
    native, output = run_asset_tool(args, '{"status":"Succeeded"}')
    assert {command, *expected} <= set(native)
    assert ("--apply" in native) == (not dry_run)
    assert "--dry-run" not in native
    assert json.loads(output)["status"] == "Succeeded"


@pytest.mark.parametrize("selection", [[], ["/Game", "--all"]])
def test_resave_requires_exactly_one_selection_style(selection):
    with pytest.raises(DevToolError, match="scope|--all"):
        run_asset_tool(["asset", "resave", *selection])


def test_default_check_is_read_only_and_reuses_repository(monkeypatch):
    repository = RepositoryContext.load()
    project = repository.resolve(repository.config.paths.default_game_project)
    monkeypatch.setattr(RepositoryContext, "load", lambda *a, **kw: pytest.fail("repository rediscovered"))
    native, output = run_asset_tool(["asset", "--format", "json"], report(
        package("/Engine/A"), package("/Game/B", compatibility="Incompatible", code="UnknownField"),
    ), repository=repository)
    assert {"check", f"--project={project}", "--json"} <= set(native)
    assert "--apply" not in native
    parsed = json.loads(output)
    assert parsed["schemaVersion"] == 3
    assert [item["packagePath"] for item in parsed["packages"]] == ["/Engine/A", "/Game/B"]
    assert parsed["packages"][1]["findings"][0]["code"] == "UnknownField"


def test_check_explicit_project_and_missing_descriptor(tmp_path):
    project = tmp_path / "Test.dproject"
    project.write_text("{}")
    args = ["asset", "check", "--project", str(project)]
    native, _ = run_asset_tool(args, report())
    assert f"--project={project}" in native
    project.unlink()
    with pytest.raises(DevToolError, match="Project descriptor was not found"):
        run_asset_tool(args)


def test_checked_in_report_matches_schema():
    schema = Path(__file__).resolve().parents[1] / "schemas/asset-audit-v3.schema.json"
    validate(json.loads((FIXTURE_ROOT / "asset-audit-v3.json").read_bytes()), json.loads(schema.read_bytes()))


def test_human_output_groups_orthogonal_states():
    failed = package("/Game/A", inspection="Failed", compatibility="Unsupported", freshness="Stale", code="IoFailure")
    _, output = run_asset_tool(["asset"], report(failed))
    assert "Unsupported (1):" in output
    assert "Failed (1):" in output
    assert "Stale (1):" in output


def test_human_output_exposes_resave_evidence() -> None:
    value = with_canonicalization_evidence(package("/Game/Legacy"))
    with_deprecated_route_evidence(value)
    _, output = run_asset_tool(["asset"], report(value))
    assert "1 resave recommended" in output
    assert "Resave recommended (1):" in output
    assert "Durin::OldAsset -> Durin::CurrentAsset" in output
    assert "Durin::DExample.OldValue -> OldValue_DEPRECATED" in output


def test_rejects_unstable_order_and_unknown_schema_names() -> None:
    with pytest.raises(DevToolError, match="order"):
        run_asset_tool(["asset"], report(package("/Game/B"), package("/Game/A")))
    with pytest.raises(DevToolError, match="NewCode"):
        run_asset_tool(["asset"], report(package("/Game/A", code="NewCode")))
