"""Read existing CMake/Ninja MSVC link and compile evidence for explicit Win64 audits."""

import ctypes
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def arguments(command):
    # The compile database uses Windows quoting, including escaped string defines.
    split = ctypes.windll.shell32.CommandLineToArgvW
    split.argtypes = (ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_int))
    split.restype = ctypes.POINTER(ctypes.c_wchar_p)
    count = ctypes.c_int()
    argv = split(command, ctypes.byref(count))
    if not argv:
        raise ctypes.WinError()
    try:
        return argv[:count.value]
    finally:
        ctypes.windll.kernel32.LocalFree(ctypes.cast(argv, ctypes.c_void_p))


def compile_flags(entry):
    args = arguments(entry["command"])
    require(not any(arg.startswith("@") for arg in args), "Unexpanded compiler response file")
    require(not any(arg in ("/GL", "-GL") for arg in args),
            f"{entry['file']}: LTO requires additional map or debug evidence")
    return args


def preprocess(build, args, source, text):
    # Keep language, definitions, includes and forced includes independently of PCH ordering.
    flags = [arg for arg in args if arg not in ("-c", "/c", source)
             and not arg.startswith(("/Yu", "/Yc", "/Fp", "/Fo", "/Fd"))]
    with tempfile.TemporaryDirectory(dir=build) as directory:
        probe = Path(directory) / "Probe.cpp"
        probe.write_text(text, encoding="utf-8")
        return subprocess.check_output([*flags, "/Y-", "/EP", probe], cwd=build)


def ninja_paths(text):
    return [Path(token.replace("$:", ":").replace("$ ", " ").replace("$$", "$"))
            for token in re.split(r"(?<!\$) +", text.strip())]


class MsvcBuild:
    def __init__(self, build, config, variant):
        self.root = build
        cache = dict(re.findall(r"^(\w+):\w+=(.*)$", (build / "CMakeCache.txt").read_text(encoding="utf-8"), re.M))
        require(cache["CMAKE_BUILD_TYPE"] == config and cache["DURIN_RUNTIME_VARIANT"] == variant
                and Path(cache["CMAKE_HOME_DIRECTORY"]) == Path.cwd(), f"Wrong CMake cache in {build}")
        require(not os.getenv("CL") and not os.getenv("_CL_"), "Unexpected ambient MSVC flags")
        self.dumpbin = Path(cache["CMAKE_CXX_COMPILER"]).with_name("dumpbin.exe")
        entries = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
        self.commands = {Path(entry["output"]): entry for entry in entries}
        self.images = {}
        self.inputs = {}
        rule = re.compile(rf": CXX_(?:SHARED_LIBRARY|EXECUTABLE)_LINKER__(\w+)_{config} ")
        with (build / "build.ninja").open(encoding="utf-8") as graph:
            for line in graph:
                match = rule.search(line)
                if not match:
                    continue
                module = match[1]
                self.images[module] = build / ninja_paths(line[6:match.start()])[0]
                paths = ninja_paths(line[match.end():].partition(" |")[0])
                self.inputs[module] = [p for p in paths if p.suffix == ".obj"]

    def linked_objects(self, modules):
        objects = set()
        for module in sorted(modules):
            image = self.images[module]
            linked = image.stat().st_mtime_ns
            require(self.inputs[module], f"No linked inputs for {module}")
            for obj in self.inputs[module]:
                entry = self.commands[obj]
                source = Path(entry["file"])
                compiled = (self.root / obj).stat().st_mtime_ns
                require(source.stat().st_mtime_ns <= compiled <= linked, f"Stale link input {source} -> {obj} -> {image}")
                objects.add(obj)
        return sorted(objects)

    def symbols(self, objects):
        for start in range(0, len(objects), 12):
            batch = objects[start:start + 12]
            data = subprocess.check_output([self.dumpbin, "/nologo", "/symbols", *batch], cwd=self.root)
            require(data.count(b"COFF SYMBOL TABLE") == len(batch), f"Incomplete COFF tables: {batch}")
            yield batch, data

    def image_tables(self, module):
        image = self.images[module]
        imports = subprocess.check_output([self.dumpbin, "/nologo", "/imports", image])
        exports = subprocess.check_output([self.dumpbin, "/nologo", "/exports", image])
        require(b".dll" in imports.lower(), f"No imports in {image}")
        return imports, exports


def has_external(data, marker, *, defined):
    section = b" SECT" if defined else b" UNDEF "
    return marker in data and re.search(section + rb".*External .*" + re.escape(marker), data) is not None
