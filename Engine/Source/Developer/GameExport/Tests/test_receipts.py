"""Completed-build receipt publication, independent of source-dev orchestration."""
import json
from pathlib import Path
import sys
import pytest
from test_contracts import validator

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Source/Programs/DurinBuildTool"))
from durin_build_tool import target_receipt
from durin_build_tool.target_receipt import publish as PUBLISH


def fixture(tmp_path):
    engine=tmp_path/'Engine'; project=tmp_path/'Game/Game.dproject'; artifacts=tmp_path/'Build'
    engine.mkdir(); project.parent.mkdir(); artifacts.mkdir()
    project.write_text('{"ProjectName":"Game"}')
    (engine/'Core.dll').write_bytes(b'completed core'); (engine/'Game.exe').write_bytes(b'completed launcher')
    spec=artifacts/'Build.inputs'
    spec.write_text('1.0\nWin64\nx64\nDebug\nDurinGame\nfixture-abi\nGame\ncrt\t14.44.35207.0\n'+
        'module\tCore\tEngine\t\t\nmodule\tDurinLauncher\tEngine\tCore\t\n'+
        'product\tCore\tNativeLibrary\t'+str(engine/'Core.dll')+'\tBinaries/Win64/Core.dll\t\t\n'+
        'product\tDurinLauncher\tExecutable\t'+str(engine/'Game.exe')+'\tBinaries/Win64/Game.exe\t\t\n')
    return dict(inputs=spec, workspace=tmp_path, artifacts=artifacts, project=project,
        catalog=artifacts/'missing-catalog.json', output=artifacts/'TargetReceipt.json')


def test_completed_receipt_is_deterministic_bounded_and_schema_valid(tmp_path):
    args=fixture(tmp_path); receipt=PUBLISH(**args)
    validator('target-receipt-v3.schema.json').validate(receipt)
    original=args['output'].read_bytes()
    (tmp_path/'Engine/Unrelated.dll').write_bytes(b'unrelated/stale')
    PUBLISH(**args)
    assert args['output'].read_bytes()==original
    assert len(receipt['Products'])==2
    assert receipt['Identity']['EngineBuild'].startswith('1.0:')


def test_publication_hashes_each_shared_source_once(tmp_path, monkeypatch):
    args = fixture(tmp_path)
    engine_spec = args['artifacts'] / 'Engine.inputs'
    engine_spec.write_text(args['inputs'].read_text().replace('\nGame\n', '\nEngine\n'))
    prerequisite = args['artifacts'] / 'Engine.json'
    local = args['project'].parent / 'Core.dll'
    local.write_bytes(b'project product')
    with args['inputs'].open('a') as out:
        for dest in ('A', 'B'):
            out.write(f'file\tCore\t{local}\tData/{dest}\tRuntimeData\t\t\n')
    expected = PUBLISH(**args)
    reads = []
    sha256 = target_receipt.file_sha256

    def counted(path):
        reads.append(path)
        return sha256(path)

    monkeypatch.setattr(target_receipt, 'file_sha256', counted)
    engine = PUBLISH(**dict(args, inputs=engine_spec, output=prerequisite))
    assert PUBLISH(**args, engine_receipt=prerequisite) == expected
    assert sorted(reads) == sorted([tmp_path / 'Engine/Core.dll', tmp_path / 'Engine/Game.exe', local])

    engine['Identity']['Configuration'] = 'Release'
    prerequisite.write_text(json.dumps(engine))
    with pytest.raises(ValueError, match='Rebuild EngineGameReceipt'):
        PUBLISH(**args, engine_receipt=prerequisite)
    assert not args['output'].exists()


def test_missing_declared_product_retires_success_receipt(tmp_path):
    args=fixture(tmp_path); PUBLISH(**args)
    (tmp_path/'Engine/Core.dll').unlink()
    with pytest.raises(FileNotFoundError): PUBLISH(**args)
    assert not args['output'].exists()


def test_collision_is_rejected_without_leaving_success(tmp_path):
    args=fixture(tmp_path); PUBLISH(**args)
    with args['inputs'].open('a') as out:
        out.write('file\tCore\t'+str(tmp_path/'Engine/Core.dll')+'\tBinaries/Win64/game.EXE\tRuntimeData\t\t\n')
    with pytest.raises(ValueError,match='Colliding'): PUBLISH(**args)
    assert not args['output'].exists()


def test_workspace_root_cannot_authorize_a_runtime_product(tmp_path):
    args=fixture(tmp_path)
    loose=tmp_path/'Loose.dll'; loose.write_bytes(b'outside product roots')
    text=args['inputs'].read_text().replace(str(tmp_path/'Engine/Core.dll'),str(loose))
    args['inputs'].write_text(text)
    with pytest.raises(ValueError,match='outside declared roots'): PUBLISH(**args)
    assert not args['output'].exists()


def test_receipt_carries_plugin_compatibility_and_binary_binding(tmp_path):
    args=fixture(tmp_path)
    with args['inputs'].open('a') as out:
        out.write('module\tWater\tWater\tCore\t\nproduct\tWater\tNativeLibrary\t'+str(tmp_path/'Engine/Core.dll')+'\tBinaries/Win64/Water.dll\t\t\n')
    args['catalog'].write_text(json.dumps(dict(Modules=[dict(Name='Water',Owner='Water',Host='Runtime',Phase='Providers')],Inputs=[dict(Path='Plugin/Water',Hash='descriptor-hash')])))
    receipt=PUBLISH(**args)
    validator('target-receipt-v3.schema.json').validate(receipt)
    water=next(m for m in receipt['Modules'] if m['Name']=='Water')
    assert water['Binary']=='Binaries/Win64/Water.dll' and water['Phase']=='Providers'
    assert receipt['BuildInputs']==[dict(Path='Plugin/Water',Hash='descriptor-hash')]


def test_macos_receipt_binds_arm64_and_system_policy(tmp_path):
    args = fixture(tmp_path)
    inputs = args["inputs"]
    text = inputs.read_text().replace("Win64", "MacOS").replace("x64", "arm64")
    inputs.write_text(text.replace("crt\t14.44.35207.0\n", ""))
    receipt = PUBLISH(**args)
    schema = validator("target-receipt-v3.schema.json")
    schema.validate(receipt)
    assert receipt["Prerequisites"] == {"SystemPolicy": "macos-system-v1", "Provenance": "fixture-abi"}
    receipt["Identity"]["Platform"] = "Win64"
    receipt["Identity"]["Architecture"] = "x64"
    assert not schema.is_valid(receipt)
    inputs.write_text(text.replace("arm64", "x64"))
    with pytest.raises(ValueError, match="Unsupported receipt target"):
        PUBLISH(**args)
