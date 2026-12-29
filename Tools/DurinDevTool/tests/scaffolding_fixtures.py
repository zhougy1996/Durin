import json
from pathlib import Path


SANDBOX = Path("Sandbox/Sandbox.dproject")


def write_json(path: Path, value: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def create_workspace(root: Path, *, with_manifest: bool) -> None:
    projects = {
        "Engine": {
            "Core": "Source/Runtime/Core",
            "AssetCore": "Source/Runtime/AssetCore",
            "DurinEd": "Source/Editor/DurinEd",
        },
        "Sandbox": {"Sandbox": "Source/Runtime/Sandbox"},
    }
    for name, modules in projects.items():
        project = root / name
        descriptor = {
            "ProjectName": name,
            "ModuleDirs": modules,
            "BaseModules": ["Core" if name == "Engine" else "Sandbox"],
            "ExtraModules": {
                "DurinEditor": {"Modules": ["DurinEd"] if name == "Engine" else []},
                "DurinGame": {"Modules": []},
            },
        }
        if with_manifest:
            descriptor["Tests"] = {"Native": {"Root": "Tests/Native"}}
        write_json(project / f"{name}.dproject", descriptor)
        if with_manifest:
            (project / "CMakeLists.txt").write_text(f"add_durin_project({name})\n")
        for module, relative in modules.items():
            folder = project / relative
            data = {"ModuleName": module}
            if module != "Core":
                data["PrivateDependencies"] = ["Core"]
            write_json(folder / f"{module}.dmodule", data)
            (folder / "CMakeLists.txt").write_text(f"add_durin_module({module})\n")

    if with_manifest:
        write_json(root / "Durin.dworkspace", {"Projects": ["Engine/Engine.dproject", SANDBOX.as_posix()]})
        cmake = "add_durin_workspace()\n"
    else:
        cmake = 'add_subdirectory(Engine)\nadd_subdirectory("Sandbox")\n'
    (root / "CMakeLists.txt").write_text(cmake)
