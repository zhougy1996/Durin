"""Opt-in native acceptance. Uses dedicated tests or explicitly selected disposable product processes."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
from uuid import UUID
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from CrashTool.analysis import analyze_crash
from CrashTool.artifacts import read_artifact
from CrashTool.symbols import identities

ROOT = Path(__file__).resolve().parents[2]


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def qualify(config: str, mode: str, output: Path) -> None:
    exe = (ROOT / "Engine/Binaries/MacOS" / config /
           "Tests/DurinEditor/Bin/MacOSProcessCrashHandlerTests")
    directory = output / mode
    directory.mkdir()
    # Separate incident histories for each case, retaining the original Mach-O UUID.
    probe = directory / f"DurinFault-{config}-{mode}"
    shutil.copy2(exe, probe)
    command = [str(probe), "--gtest_also_run_disabled_tests",
               "--gtest_filter=FMacOSProcessCrashHandlerTests.DISABLED_NativeFault"]
    with (directory / "probe.log").open("w") as log:
        result = subprocess.run(command, cwd=directory, timeout=15, stdout=log, stderr=subprocess.STDOUT,
                                env=dict(os.environ, DURIN_PROBE_ROOT=str(directory), DURIN_PROBE_MODE=mode))
    memory = mode not in ("abort", "terminate")
    expected = (-signal.SIGBUS, -signal.SIGSEGV) if memory else (-signal.SIGABRT,)
    if mode.endswith("unmapped"):
        expected = (-signal.SIGSEGV,)
    require(result.returncode in expected, f"{mode} exited {result.returncode}, see {directory}")
    context, = directory.glob("Crashes/*/*-CrashContext-v1.txt")
    artifact = read_artifact(context)
    require(artifact.complete and not artifact.diagnostic, f"Incomplete context: {artifact.diagnostic}")
    require(artifact.values["BuildConfiguration"] == config, "Unexpected configuration")
    analysis = analyze_crash(artifact, ROOT / "Build/Symbols/MacOS", wait=20, log_directory=directory)
    require(analysis.exit_code == 0, f"{analysis.diagnostic} See {directory}")
    report = json.loads(analysis.log_path.with_suffix(".json").read_text())
    thread = report["threads"][report["faultingThread"]]
    frames = thread["frames"]
    if memory:
        require(report["exception"]["type"] == "EXC_BAD_ACCESS", "Lost original memory exception")
        expected_thread = "DurinFaultWorker" if mode.startswith("worker") else "com.apple.main-thread"
        require(thread["name"] == expected_thread, f"Wrong thread: {thread['name']}")
        if mode == "module":
            source = ROOT / "Engine/Tests/Fixtures/Crash/MacOSFault.cpp"
        else:
            source = ROOT / "Engine/Tests/Native/EngineTests/Private/Launch/MacOSProcessCrashHandlerTests.cpp"
        line, = [n for n, text in enumerate(source.read_text().splitlines(), 1) if text.strip() == "*Page = 1;"]
        require(frames[0].get("file") == source.name and frames[0].get("line") == line,
                f"Wrong fault instruction: {frames[0]}")
    else:
        source = "MacOSProcessCrashHandler.cpp" if mode == "terminate" else "MacOSProcessCrashHandlerTests.cpp"
        require(any(frame.get("file") == source for frame in frames), f"Lost {source} in abort stack")
    print(f"{config} {mode} passed: {analysis.log_path}", flush=True)


def verify_export(export: Path) -> Path:
    symbols = export / "Delivery.evidence/Symbols"
    images = json.loads((symbols / "Symbols.json").read_text())
    require(bool(images), "Empty exported symbol manifest")
    with zipfile.ZipFile(export / "Game.zip") as archive:
        require(not any(".dSYM" in name or name.endswith("/Symbols.json") for name in archive.namelist()),
                "Private symbols found in Game.zip")
    for image in images:
        relative = Path(image["Image"])
        require(relative.parent == Path("Binaries/MacOS"), f"Unexpected image: {relative}")
        image_id = str(UUID(image["Uuid"]))
        if not image["Available"]:
            print(f"No bundled dSYM for {relative}")
            continue
        bundle, = (symbols / image_id).glob("*.dSYM")
        expected = {(image_id, image["Architecture"])}
        require(identities(export / "Delivery" / relative) == identities(bundle) == expected,
                f"Wrong exported symbols for {relative}")
    return symbols


def qualify_product(config: str, variant: str, output: Path, export: Path | None = None) -> None:
    # Wait before the application loop. Signal only the disposable child we own.
    directory = output / ("Relocated" if export else variant)
    directory.mkdir()
    if export:
        symbols = verify_export(export)
        delivery = directory / "Delivery"
        shutil.copytree(export / "Delivery", delivery)
        require(not any(delivery.rglob("*.dSYM")), "Private symbols in delivery")
        exe = delivery / "Binaries/MacOS/Sandbox"
        args = [f"--user-data-root={directory / 'User'}"]
    else:
        symbols = ROOT / "Build/Symbols/MacOS"
        exe = ROOT / "Engine/Binaries/MacOS" / config / "Runtime" / variant / variant
        args = [f"--project={ROOT / 'Sandbox/Sandbox.dproject'}"]
        if variant == "DurinGame":
            args.extend(["--source-game", f"--engine-root={ROOT / 'Engine'}"])
    with subprocess.Popen([str(exe), *args, f"--wait-for-process={os.getpid()}"], cwd=directory) as child:
        try:
            try:
                child.wait(timeout=12)
            except subprocess.TimeoutExpired:
                child.send_signal(signal.SIGABRT)
                require(child.wait(timeout=15) == -signal.SIGABRT, "Unexpected child exit")
            else:
                raise RuntimeError(f"{exe} exited before the startup wait")
        finally:
            if child.poll() is None:
                child.kill()
    context, = (exe.parent / "Crashes").glob(f"*-{child.pid}/*-CrashContext-v1.txt")
    artifact = read_artifact(context)
    require(artifact.complete and artifact.values["BuildConfiguration"] == config
            and artifact.values["RuntimeVariant"] == variant, "Wrong product context")
    analysis = analyze_crash(artifact, symbols, wait=20, log_directory=directory)
    require(analysis.exit_code == 0, analysis.diagnostic)
    report = json.loads(analysis.log_path.with_suffix(".json").read_text())
    frames = report["threads"][report["faultingThread"]]["frames"]
    files = {frame.get("file") for frame in frames}
    expected = {"MacOSPlatformProcess.cpp", "ApplicationRunner.cpp"}
    # Optimized main can tail-branch into Launch and disappear from the stack.
    if config == "Debug" or any(report["modules"][frame["module"]]["name"] == exe.name for frame in frames):
        expected.add("Main.cpp")
    require(expected <= files, f"Missing source frames {expected - files}: {analysis.log_path}")
    print(f"{config} {exe.name} passed: {analysis.log_path}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("configuration", choices=("Debug", "Release"))
    parser.add_argument("--products", action="store_true", help="test local Editor and Game startup")
    parser.add_argument("--export", type=Path, help="test an archived Sandbox export after relocation")
    args = parser.parse_args()
    output = Path(tempfile.mkdtemp(prefix="CrashQualification-", dir=ROOT / "Build"))
    if args.products:
        for variant in ("DurinEditor", "DurinGame"):
            qualify_product(args.configuration, variant, output)
    if args.export:
        qualify_product(args.configuration, "DurinGame", output, args.export.resolve())
    if not args.products and not args.export:
        for mode in ("main", "worker", "unmapped", "worker-unmapped", "module", "abort", "terminate"):
            qualify(args.configuration, mode, output)
