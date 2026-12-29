"""Validate native-test graph behavior through the deployment plan consumed by CMake."""
import json
from pathlib import Path
import subprocess
import sys

import pytest

from build_probe import ROOT, check_reconfigure, copy_tool


HEADER = "native-test-graph\t1\n"


def node(name, links="", scope="Engine", revision=1, *, kind="INTERFACE_LIBRARY", imported=False, files=""):
    return f"node\t{scope}\t.\tDebug\t{revision}\t{name}\tsrc\t{kind}\t{str(imported).upper()}\t{files}\t{links}"


def root(name, scope="Engine", revision=1, runtime="", destination="Test Bin"):
    return f"root\t{scope}\t.\tDebug\t{revision}\t{name}\tCMakeLists.txt\t{destination}\t{runtime}"


@pytest.fixture
def graph(tmp_path, dbt):
    def publish(rows, names, *, windows=False, header=HEADER, expected=0):
        (tmp_path / "graph.tsv").write_text(header + "".join(row + "\n" for row in rows), encoding="utf-8")
        (tmp_path / "tests.tsv").write_text("".join(
            f"target\t{name}\tordinary\tgraph\t\t\t\t\t.\t\t\t\n" for name in names
        ), encoding="utf-8")
        error = dbt("native-test-registry", "--records", "tests.tsv", "--output", "registry.json",
                    "--source-dir", ".", "--binary-dir", ".", "--graph", "graph.tsv",
                    "--deployment-plan", "plan.json", *(["--windows"] if windows else []), expected=expected)
        if expected:
            return error
        return json.loads((tmp_path / "plan.json").read_bytes())

    return publish


def sources(plan, name, *, destination=None):
    writers = [plan["writers"][key] for dep in plan["tests"][name] for key in plan["groups"].get(dep, [dep])]
    if destination is not None:
        assert {writer["bin"] for writer in writers} == {destination}
    return [writer.get("target") or writer["file"] for writer in writers]


def test_empty_graph_has_no_deployments(graph):
    assert not graph([], [])["tests"]


def test_shared_cycle_diamond_and_scoped_revisions(graph):
    rows = [
        node("One", "A"), root("One"), node("Two", "B"), root("Two"),
        node("A", "B;Left;Right;B"), node("B", "A", files="/b.dll"),
        node("Left", "Leaf"), node("Right", "Leaf"), node("Leaf", files="/leaf.dll"),
        node("Other", "A", "Sandbox"), node("A", scope="Sandbox"), root("Other", "Sandbox"),
        node("Three", "A", revision=2), root("Three", revision=2),
        node("Leaf", "Late", revision=2), node("Late", revision=2, files="/late.dll"),
    ]
    plan = graph(rows, ["One", "Two", "Other", "Three"])
    assert sorted(sources(plan, "One")) == sorted(sources(plan, "Two")) == ["/b.dll", "/leaf.dll"]
    assert not sources(plan, "Other")
    assert sorted(sources(plan, "Three")) == ["/b.dll", "/late.dll"]


def test_deployment_uses_declaration_metadata_and_independent_runtime_roots(graph):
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
        plan = graph(records, ["One", "Two"])
        assert set(sources(plan, "One")) == {"Module", "Plugin", "Shared", "/lib/shared.dll", "/data/before.dat"}
        assert set(sources(plan, "Two")) == {"Shared", "/lib/shared.dll", "/data/after;v2.dat"}


def test_shared_deployment_respects_destination_and_inputs(graph):
    rows = [node("A", kind="SHARED_LIBRARY"), node("B", files="/pkg/lib.dll")]
    for name, links, destination in (("First", "A;B", "/bin"), ("Second", "B;A", "/bin"),
                                     ("Other", "A;B", "/other"), ("Small", "A", "/bin"),
                                     ("Tiny", "A", "/bin")):
        rows.extend([node(name, links), root(name, destination=destination)])
    plan = graph(rows, ["First", "Second", "Other", "Small", "Tiny"])
    tests = plan["tests"]
    assert tests["First"] == tests["Second"]
    assert len(tests["First"]) == 1
    for name, destination in (("First", "/bin"), ("Other", "/other")):
        assert sorted(sources(plan, name, destination=destination)) == ["/pkg/lib.dll", "A"]
    assert tests["Small"] == tests["Tiny"]
    assert sources(plan, "Small") == ["A"]


def test_windows_collision_preserves_previous_deployment(tmp_path, graph):
    rows = [node("X", files="C:/pkg/../pkg/Tool.dll"), root("X", destination="C:/Bin"),
            node("Y", files="c:/PKG/tool.dll"), root("Y", destination="c:/bin"),
            node("Z", files="C:/other/tool.dll"), root("Z", destination="C:/Second")]
    plan = graph(rows, ["X", "Y", "Z"], windows=True)
    assert plan["tests"]["X"] == plan["tests"]["Y"]
    registry = tmp_path / "registry.json"
    previous = registry.read_bytes()
    rows.extend([node("New", files="C:/other/tool.dll"), root("New", destination="C:/Bin")])
    error = graph(rows, ["X", "Y", "Z", "New"], windows=True, expected=1)
    assert "runtime deployment collision" in error
    assert registry.read_bytes() == previous
    assert json.loads((tmp_path / "plan.json").read_bytes()) == plan


def test_posix_deployment_is_case_sensitive(graph):
    rows = [node("X", files="/a/Tool.dll;/b/tool.dll"), root("X")]
    assert set(sources(graph(rows, ["X"]), "X")) == {"/a/Tool.dll", "/b/tool.dll"}


@pytest.mark.parametrize("rows,reason", [
    (["invalid"], "Unknown graph record"),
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
    ([node("X", revision=0)], "Invalid graph revision"),
    ([node("X"), root("X"), root("X", revision=2)], "Duplicate test root X"),
    ([node("X")], "test roots differ"),
])
def test_invalid_graph_reports_source(graph, rows, reason):
    error = graph(rows, ["X"], expected=1)
    assert "graph.tsv:" in error and reason in error


def test_version_is_required(graph):
    error = graph([], [], header="native-test-graph\t2\n", expected=1)
    assert "graph.tsv:1:" in error and "version 1" in error


def test_cmake_deployment_uses_dependencies_visible_at_declaration(ninja_workspace):
    workspace, build = ninja_workspace
    package = copy_tool(
        workspace, "BuildRecords.cmake", "DurinBuildTool.cmake", "Project/TargetDependencyClosure.cmake",
        "Testing/NativeTestDeployment.cmake", "Testing/NativeTestRegistry.cmake", "Testing/NativeTestGraph.cmake",
    )
    subprocess.run(["cmake", "-G", "Ninja", "-S", ROOT / "CMake/Tests/Fixtures/NativeTestGraph",
                    "-B", build, "-DCMAKE_BUILD_TYPE=Debug", f"-DDURIN_WORKSPACE_DIR={workspace.as_posix()}",
                    f"-DPython_EXECUTABLE={Path(sys.executable).as_posix()}"], check=True)
    plan = json.loads((build / "DurinNativeTestDeployment.json").read_bytes())

    def files(name):
        return {Path(path).name for path in sources(plan, name)}

    assert files("Before") == {"extra.dll"}
    assert files("AfterOptional") == {"extra.dll", "optional.dll"}
    assert files("AfterLink") == files("Unchanged") == {"extra.dll", "optional.dll", "linked.dll"}
    assert files("WithoutFile") == files("AfterLink")
    assert files("WithFile") == files("AfterLink") | {"late.dll"}
    for label in ("First", "Second"):
        assert files(label + "Test") == {"extra.dll", f"{label} runtime.dll"}
    check_reconfigure(build, changed=[package / module for module in (
        "native_test_graph.py", "target_graph.py", "native_test_deployment.py", "file_utils.py",
    )])
