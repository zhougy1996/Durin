"""Publish a completed native availability receipt; never infer products from directories."""
import hashlib
import json
from pathlib import Path

from durin_build.build_depfile import write_depfile
from durin_build.deployment_paths import validate_deployment_destination

from .build_identity import read_identity
from .file_utils import file_sha256


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(',', ':'), ensure_ascii=False)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def publish(inputs, workspace, artifacts, project, catalog, output, depfile=None):
    # Retire the old success marker before processing. A failed publication cannot
    # leave a success receipt for this invocation.
    output.unlink(missing_ok=True)
    identity, name, rows = read_identity(inputs, game=True)
    platform = identity.Platform
    abi = identity.ToolchainABI
    roots = {'Engine': workspace / 'Engine', 'Project': project.parent, 'Artifacts': artifacts, 'Dependencies': (workspace/'Engine/External').resolve(), 'Workspace': workspace}
    def source(path, host_input=False):
        path = path.resolve(strict=True)
        for root, base in roots.items():
            if root == "Workspace" and not host_input:
                continue
            if path.is_relative_to(base.resolve()):
                return dict(Root=root, Path=path.relative_to(base.resolve()).as_posix())
        if host_input:
            return dict(Root='Host', Path=path.as_posix())
        raise ValueError('Receipt source is outside declared roots: ' + str(path))
    modules, products, captured, destinations = {}, [], {}, set()
    crt_minimum = None
    dependencies = []
    cook_compatibility = None
    for row in rows:
        if row.tag == 'crt':
            crt_minimum = row.required_value()
        elif row.tag == 'compat-file':
            path = Path(row.required_value())
            data = path.read_bytes()
            cook_compatibility = data.decode('ascii').strip()
            ref = source(path)
            captured[canonical(ref)] = dict(**ref, Sha256=sha(data))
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
            record = dict(Owner=modules[module]['Owner'], Module=module, Host='Runtime', Source=source(Path(path)),
                          Destination=destination, Kind=kind, Sha256=file_sha256(Path(path)))
            if license or provenance:
                if not license or not provenance:
                    raise row.error('Redistributed files require both license and provenance')
                record.update(License=license, Provenance=provenance)
            products.append(record)
            modules[module]['RuntimeFiles'].append(destination)
        elif row.tag == 'input':
            path = Path(row.required_value())
            ref = source(path, host_input=True)
            dependencies.append(path)
            captured[canonical(ref)] = dict(**ref, Sha256=file_sha256(path))
        else:
            raise row.error(f'Unknown build input record: {row.tag}')
    for module in modules.values():
        if any(edge not in modules for edge in module['Linked'] + module['Dynamic']):
            raise ValueError('Missing declared module edge')
        module['RuntimeFiles'].sort()
    spec_ref = source(inputs)
    captured[canonical(spec_ref)] = dict(**spec_ref, Sha256=file_sha256(inputs))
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
    input_records = sorted(captured.values(), key=lambda x: (x['Root'], x['Path']))
    if not cook_compatibility:
        raise ValueError("Missing Cook schema/provider compatibility")
    if platform == 'Win64' and not crt_minimum:
        raise ValueError('Missing actual CRT toolset requirement')
    core = native_binary('Core')
    build = identity.manifest(core['Sha256'])
    if platform == 'Win64':
        build['Architecture'] = 'x64'
    build.update(Project=name, Target='DurinLauncher')
    receipt = dict(SchemaVersion=1, Status='succeeded', Identity=build,
        CookCompatibility=cook_compatibility, Inputs=input_records, BuildInputs=catalog_data["Inputs"], InputFingerprint=sha(''.join(x['Root']+'/'+x['Path']+':'+x['Sha256']+'\n' for x in input_records).encode()),
        SelectionFingerprint=sha(canonical(selection).encode()),
        Products=sorted(products, key=lambda x:x['Destination']), Modules=[modules[n] for n in sorted(modules)],
        Prerequisites=dict(SystemPolicy='macos-system-v1', Provenance=abi) if platform == 'MacOS' else
            dict(SystemPolicy='win64-system-v1', CRT='developer-debug-crt' if identity.Configuration=='Debug' else 'vcredist-x64',
            MinimumVersion=crt_minimum, Provenance=abi, License='Microsoft Visual Studio runtime terms'))
    output.parent.mkdir(parents=True, exist_ok=True)
    if depfile:
        write_depfile(depfile, output, dependencies)
    temp = output.with_suffix('.tmp'); temp.write_text(canonical(receipt), encoding='utf-8'); temp.replace(output)
    return receipt
