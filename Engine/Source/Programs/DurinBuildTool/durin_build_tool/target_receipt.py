"""Publish a completed native availability receipt; never infer products from directories."""
import hashlib
import json
import re
from pathlib import Path

from durin_build.deployment_paths import validate_deployment_destination

from .build_identity import read_identity
from .file_utils import file_sha256


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(',', ':'), ensure_ascii=False)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def engine_hashes(receipt):
    # Ninja orders this build prerequisite. Project paths have a different
    # base in each receipt, even when their relative names match.
    hashes = {}
    try:
        if receipt['SchemaVersion'] != 3 or receipt['Status'] != 'succeeded':
            raise ValueError
        for product in receipt['Products']:
            ref, digest = product['Source'], product['Sha256']
            if ref['Root'] == 'Project':
                continue
            key = ref['Root'], ref['Path']
            if not re.fullmatch('[0-9a-f]{64}', digest) or hashes.setdefault(key, digest) != digest:
                raise ValueError
    except (KeyError, TypeError, ValueError) as exc:
        raise ValueError('Invalid shared products. Rebuild EngineGameReceipt') from exc
    return hashes


def publish(inputs, workspace, artifacts, project, catalog, output, engine_receipt=None):
    # Retire the old success marker before processing. A failed publication cannot
    # leave a success receipt for this invocation.
    output.unlink(missing_ok=True)
    identity, name, rows = read_identity(inputs, game=True)
    platform = identity.Platform
    abi = identity.ToolchainABI
    roots = {'Engine': (workspace / 'Engine').resolve(), 'Project': project.parent.resolve(),
             'Artifacts': artifacts.resolve(), 'Dependencies': (workspace / 'Engine/External').resolve()}
    engine = json.loads(engine_receipt.read_bytes()) if engine_receipt else None
    hashes = engine_hashes(engine) if engine_receipt else {}

    def product_source(path):
        path = path.resolve(strict=True)
        for root, base in roots.items():
            if path.is_relative_to(base):
                relative = path.relative_to(base).as_posix()
                key = root, relative
                if key not in hashes:
                    hashes[key] = file_sha256(path)
                return dict(Root=root, Path=relative), hashes[key]
        raise ValueError('Receipt source is outside declared roots: ' + str(path))

    modules, products, destinations = {}, [], set()
    crt_minimum = None
    for row in rows:
        if row.tag == 'crt':
            crt_minimum = row.required_value()
        elif row.tag == 'module':
            module, owner, linked, dynamic = row.fields(4)
            if module in modules:
                raise row.error('Colliding normalized target identity: ' + module)
            modules[module] = dict(Name=module, Owner=owner, Host='Runtime', Linked=sorted(set(filter(None, linked.split(';')))),
                                   Dynamic=sorted(set(filter(None, dynamic.split(';')))), RuntimeFiles=[])
        elif row.tag in ('product', 'file'):
            module, *values = row.fields(6)
            if module not in modules:
                raise row.error(f'Unknown module for {row.tag}: {module}')
            if row.tag == 'product':
                kind, path, destination, license, provenance = values
            else:
                path, destination, kind, license, provenance = values
            if kind not in ('Executable', 'NativeLibrary', 'RuntimeData', 'License'):
                raise row.error('Unknown runtime file category')
            try:
                validate_deployment_destination(destination)
            except ValueError as exc:
                raise row.error(str(exc)) from exc
            if destination.casefold() in destinations:
                raise row.error('Colliding deployment destination: ' + destination)
            destinations.add(destination.casefold())
            source, digest = product_source(Path(path))
            record = dict(Owner=modules[module]['Owner'], Module=module, Host='Runtime', Source=source,
                          Destination=destination, Kind=kind, Sha256=digest)
            if license or provenance:
                if not license or not provenance:
                    raise row.error('Redistributed files require both license and provenance')
                record.update(License=license, Provenance=provenance)
            products.append(record)
            modules[module]['RuntimeFiles'].append(destination)
        else:
            raise row.error(f'Unknown build input record: {row.tag}')
    for module in modules.values():
        if any(edge not in modules for edge in module['Linked'] + module['Dynamic']):
            raise ValueError('Missing declared module edge')
        module['RuntimeFiles'].sort()
    catalog_data = json.loads(catalog.read_text(encoding='utf-8')) if catalog and catalog.is_file() else {'Modules': [], 'Inputs': []}
    # The completed receipt is also the exporter's plugin compatibility authority.
    def native_binary(name):
        for product in products:
            if product['Module'] == name and product['Kind'] == 'NativeLibrary':
                return product
        raise ValueError(f"{inputs}: Missing native library for {name}")

    for entry in catalog_data['Modules']:
        if entry['Name'] not in modules:
            raise ValueError(f"{inputs}: Missing plugin module {entry['Name']}")
        module = modules[entry['Name']]
        if module['Owner'] != entry['Owner'] or entry['Host'] != 'Runtime':
            raise ValueError('Plugin module ownership/host differs from the native build')
        binary = native_binary(entry['Name'])
        module.update(Binary=binary['Destination'], Phase=entry['Phase'])
    # Build inventory is a superset. Startup-only overrides never enter these inputs.
    selection = dict(Modules=catalog_data['Modules'], Inputs=catalog_data['Inputs'])
    if platform == 'Win64' and not crt_minimum:
        raise ValueError('Missing actual CRT toolset requirement')
    core = native_binary('Core')
    build = identity.manifest(core['Sha256'])
    if platform == 'Win64':
        build['Architecture'] = 'x64'
    build.update(Project=name, Target='DurinLauncher')
    if engine_receipt and engine.get('Identity') != dict(build, Project='Engine'):
        raise ValueError(f'{engine_receipt}: Incompatible Engine build. Rebuild EngineGameReceipt')
    receipt = dict(SchemaVersion=3, Status='succeeded', Identity=build,
        BuildInputs=catalog_data["Inputs"],
        SelectionFingerprint=sha(canonical(selection).encode()),
        Products=sorted(products, key=lambda x:x['Destination']), Modules=[modules[n] for n in sorted(modules)],
        Prerequisites=dict(SystemPolicy='macos-system-v1', Provenance=abi) if platform == 'MacOS' else
            dict(SystemPolicy='win64-system-v1', CRT='developer-debug-crt' if identity.Configuration=='Debug' else 'vcredist-x64',
            MinimumVersion=crt_minimum, Provenance=abi, License='Microsoft Visual Studio runtime terms'))
    output.parent.mkdir(parents=True, exist_ok=True)
    temp = output.with_suffix('.tmp'); temp.write_text(canonical(receipt), encoding='utf-8'); temp.replace(output)
    return receipt
