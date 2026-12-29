"""Validate the private graph through the same DBT entry point used by CMake."""
import json
from pathlib import Path
import shutil
import subprocess
import sys

import pytest


TOOL = Path(__file__).resolve().parents[1]
ROOT = TOOL.parents[3]
HEADER = "native-test-graph\t1\n"


def node(name, links="", scope="Engine", revision=1, *, kind="INTERFACE_LIBRARY", imported=False, files=""):
    return f"node\t{scope}\t.\tDebug\t{revision}\t{name}\tsrc\t{kind}\t{str(imported).upper()}\t{files}\t{links}"


def root(name, scope="Engine", revision=1, runtime="", destination="Test Bin"):
    return f"root\t{scope}\t.\tDebug\t{revision}\t{name}\tCMakeLists.txt\t{destination}\t{runtime}"


def run_graph(directory, rows, names, header=HEADER, *, windows=False):
    (directory / "graph.tsv").write_text(header + "".join(row + "\n" for row in rows), encoding="utf-8")
    (directory / "tests.tsv").write_text("".join(
        f"target\t{name}\tordinary\tgraph\t\t\t\t\t.\t\t\t\n" for name in names
    ), encoding="utf-8")
    return subprocess.run([
        sys.executable, "-I", TOOL / "durin_build_tool/__main__.py", "native-test-registry",
        "--records", "tests.tsv", "--output", "registry.json", "--source-dir", ".", "--binary-dir", ".",
        "--graph", "graph.tsv", "--deployment-plan", "plan.json",
        *(["--windows"] if windows else []),
    ], cwd=directory, capture_output=True, text=True)


@pytest.fixture
def resolve_graph(monkeypatch):
    monkeypatch.syspath_prepend(str(TOOL))
    from durin_build_tool.native_test_graph import resolve_tests

    return resolve_tests


def test_shared_cycle_diamond_and_scoped_revisions(tmp_path, resolve_graph):
    rows = [
        node("One", "A"), root("One"), node("Two", "B"), root("Two"),
        node("A", "B;Left;Right;B"), node("B", "A"), node("Left", "Leaf"),
        node("Right", "Leaf"), node("Leaf"), node("Other", "A", "Sandbox"),
        node("A", scope="Sandbox"), root("Other", "Sandbox"),
        node("Three", "A", revision=2), root("Three", revision=2),
        node("Leaf", "Late", revision=2), node("Late", revision=2),
    ]
    shared = ["A", "B", "Leaf", "Left", "Right"]
    expected = {"One": sorted(shared + ["One"]), "Two": sorted(shared + ["Two"]),
                "Other": ["A", "Other"], "Three": sorted(shared + ["Three", "Late"])}
    for records in (rows, reversed(rows)):
        result = run_graph(tmp_path, records, expected)
        assert result.returncode == 0, result.stderr
        resolved = resolve_graph(tmp_path / "graph.tsv")
        assert {name: sorted(test.linked) for name, test in resolved.items()} == expected


def test_empty_graph(tmp_path):
    result = run_graph(tmp_path, [], [])
    assert result.returncode == 0, result.stderr
    assert json.loads((tmp_path / "plan.json").read_text()) == {
        "schemaVersion": 2, "tests": {}, "groups": {}, "writers": {}}


def test_deployment_uses_declaration_metadata_and_independent_runtime_roots(tmp_path, resolve_graph):
    rows = [
        node("One", "Static"), root("One", runtime="Module;Plugin"),
        node("Static", "Object", kind="STATIC_LIBRARY", files="/data/before.dat"),
        node("Object", "Interface", kind="OBJECT_LIBRARY"), node("Interface", "Shared;Imported"),
        node("Shared", kind="SHARED_LIBRARY"),
        node("Imported", kind="SHARED_LIBRARY", imported=True, files="/lib/../lib/shared.dll"),
        node("Module", "Plugin;Shared", kind="MODULE_LIBRARY"), node("Plugin", "Module", kind="SHARED_LIBRARY"),
        node("Two", "Static", revision=2), root("Two", revision=2),
        node("Static", "Object", revision=2, kind="STATIC_LIBRARY", files=r"/data/after\;v2.dat"),
    ]
    for records in (rows, reversed(rows)):
        result = run_graph(tmp_path, records, ["One", "Two"])
        assert result.returncode == 0, result.stderr
        data = (tmp_path / "plan.json").read_bytes()
        if records is rows:
            original = data
        else:
            assert data == original
    plan = json.loads(data)
    assert len(plan["writers"]) == 6
    resolved = resolve_graph(tmp_path / "graph.tsv")
    assert resolved["One"].runtime == {"Module", "Plugin", "Shared"}
    assert not resolved["Two"].runtime
    for test, expected in (("One", {"Module", "Plugin", "Shared", "/lib/shared.dll", "/data/before.dat"}),
                           ("Two", {"Shared", "/lib/shared.dll", "/data/after;v2.dat"})):
        keys = plan["tests"][test]
        assert keys == sorted(set(keys))
        sources = [plan["writers"][key] for key in keys]
        assert {w.get("target", w.get("file")) for w in sources} == expected


def test_group_only_repeated_exact_sets_in_one_bin(tmp_path):
    rows = [node("A", kind="SHARED_LIBRARY"), node("B", files="/pkg/lib.dll")]
    for name, links, destination in (("First", "A;B", "/bin"), ("Second", "B;A", "/bin"),
                                     ("Other", "A;B", "/other"), ("Small", "A", "/bin"),
                                     ("Tiny", "A", "/bin")):
        rows.extend([node(name, links), root(name, destination=destination)])
    result = run_graph(tmp_path, rows, ["First", "Second", "Other", "Small", "Tiny"])
    assert result.returncode == 0, result.stderr
    plan = json.loads((tmp_path / "plan.json").read_text())
    tests = plan["tests"]
    group, = plan["groups"]
    assert tests["First"] == tests["Second"] == [group]
    members = plan["groups"][group]
    assert len(members) == len(tests["Other"]) == 2
    assert set(members).isdisjoint(tests["Other"])
    assert tests["Small"] == tests["Tiny"] == [key for key in members if "target" in plan["writers"][key]]


def test_writer_identity_respects_target_platform_and_bin(tmp_path):
    rows = [node("X", files="C:/pkg/../pkg/Tool.dll"), root("X", destination="C:/Bin"),
            node("Y", files="c:/PKG/tool.dll"), root("Y", destination="c:/bin"),
            node("Z", files="C:/other/tool.dll"), root("Z", destination="C:/Second")]
    result = run_graph(tmp_path, rows, ["X", "Y", "Z"], windows=True)
    assert result.returncode == 0, result.stderr
    plan = json.loads((tmp_path / "plan.json").read_text())
    assert len(plan["writers"]) == 2
    assert plan["tests"]["X"] == plan["tests"]["Y"]
    rows[-1] = root("Z", destination="C:/Bin")
    result = run_graph(tmp_path, rows, ["X", "Y", "Z"], windows=True)
    assert result.returncode == 1 and "runtime deployment collision" in result.stderr
    assert json.loads((tmp_path / "plan.json").read_text()) == plan
    rows = [node("X", files="/a/Tool.dll;/b/tool.dll"), root("X")]
    result = run_graph(tmp_path, rows, ["X"])
    assert result.returncode == 0, result.stderr
    assert len(json.loads((tmp_path / "plan.json").read_text())["writers"]) == 2


@pytest.mark.parametrize("rows,reason", [
    (["invalid"], "Unknown graph record"),
    (["node\tX"], "expected 10 fields"),
    ([node("X", "Y"), node("Y", revision=2), root("X")], "X links missing target Y"),
    ([node("X", "Y"), node("Y", scope="Other")], "X links missing target Y"),
    ([node("X"), node("X", "X")], "duplicate node X"),
    ([root("X")], "Missing target X"),
    ([root("X", runtime="Extra"), node("X")], "Missing target Extra"),
    ([root("X", runtime="Y"), node("X", "Bridge"), node("Bridge", "Y"), node("Y")],
     "lists linked target Y as runtime-only"),
    ([root("X"), node("X", files="/a/one.dll;/b/one.dll")], "runtime deployment collision"),
    ([root("X"), node("X", files="$<TARGET_FILE:Y>")], "invalid runtime path"),
    ([root("X"), node("X", files="relative.dll")], "invalid runtime file"),
    ([root("X"), node("X", "$<UNKNOWN:Y>")], "resolved target names"),
    ([node("X", "A;;B")], "resolved target names"),
    ([node("X", revision=0)], "Invalid graph revision"),
    ([node("X"), root("X"), root("X", revision=2)], "Duplicate test root X"),
    ([node("X")], "test roots differ"),
])
def test_invalid_graph_preserves_previous_results(tmp_path, rows, reason):
    for output in ("registry.json", "plan.json"):
        (tmp_path / output).write_text("previous")
    result = run_graph(tmp_path, rows, ["X"])
    assert result.returncode == 1 and not result.stdout
    assert "graph.tsv:" in result.stderr and reason in result.stderr
    for output in ("registry.json", "plan.json"):
        assert (tmp_path / output).read_text() == "previous"


def test_version_is_required(tmp_path):
    result = run_graph(tmp_path, [], [], header="native-test-graph\t2\n")
    assert result.returncode == 1
    assert "graph.tsv:1:" in result.stderr and "version 1" in result.stderr


@pytest.mark.skipif(not shutil.which("cmake") or not shutil.which("ninja"), reason="Requires CMake and Ninja")
def test_cmake_declaration_views_match_legacy_closures(tmp_path, resolve_graph):
    build = tmp_path / "build with spaces"
    workspace = tmp_path / "workspace"
    package = workspace / TOOL.relative_to(ROOT) / "durin_build_tool"
    shutil.copytree(TOOL / "durin_build_tool", package, ignore=shutil.ignore_patterns("__pycache__"))
    for rule in ("BuildRecords.cmake", "DurinBuildTool.cmake", "Project/TargetDependencyClosure.cmake",
                 "Testing/NativeTestDeployment.cmake", "Testing/NativeTestRegistry.cmake", "Testing/NativeTestGraph.cmake"):
        path = workspace / "CMake" / rule
        path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / "CMake" / rule, path)
    subprocess.run(["cmake", "-G", "Ninja", "-S", ROOT / "CMake/Tests/Fixtures/NativeTestGraph",
                    "-B", build, "-DCMAKE_BUILD_TYPE=Debug", f"-DDURIN_WORKSPACE_DIR={workspace.as_posix()}",
                    f"-DPython_EXECUTABLE={Path(sys.executable).as_posix()}"], check=True)
    expected = dict(row.split("\t") for row in (build / "expected.tsv").read_text().splitlines())
    resolved = resolve_graph(build / "DurinNativeTestGraph.tsv")
    actual = {name: sorted(test.linked) for name, test in resolved.items()}
    assert actual == {name: links.split(";") for name, links in expected.items()}
    assert "optional" not in actual["Before"] and "optional" in actual["AfterOptional"]
    assert "late" not in actual["AfterOptional"] and "late" in actual["AfterLink"]
    assert "extra" not in actual["Before"]
    assert actual["FirstTest"] == ["FirstLeaf", "FirstTest", "local"]
    assert actual["SecondTest"] == ["SecondLeaf", "SecondTest", "local"]
    rows = [line.split("\t") for line in (build / "DurinNativeTestGraph.tsv").read_text().splitlines()[1:]]
    assert all(row[-1] == "extra" for row in rows if row[0] == "root")
    assert sum(row[5] == "bridge" for row in rows) == 1
    assert {Path(row[9]).name for row in rows if row[5] == "local"} == {"First runtime.dll", "Second runtime.dll"}
    plan = json.loads((build / "DurinNativeTestDeployment.json").read_text())
    writer, = plan["tests"]["WithFile"]
    assert Path(plan["writers"][writer]["file"]).name == "late.dll"
    assert plan["tests"]["WithoutFile"] == []
    for label in ("First", "Second"):
        writer, = plan["tests"][label + "Test"]
        assert Path(plan["writers"][writer]["file"]).name == f"{label} runtime.dll"
    for module in ("native_test_graph.py", "target_graph.py", "native_test_deployment.py", "file_utils.py"):
        (package / module).touch()
        command = ["ninja", "-C", build, "build.ninja"]
        assert b"Generated native-test registry" in subprocess.check_output(command)
        assert b"Generated native-test registry" not in subprocess.check_output(command)
