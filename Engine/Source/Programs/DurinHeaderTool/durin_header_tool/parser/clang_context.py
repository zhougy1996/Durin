import hashlib
import ctypes
from pathlib import Path
import re
from typing import TypeAlias

import clang.cindex

from durin_header_tool import config as configs
from durin_header_tool.model.export_info import ExportedSymbolInfo, visible_functions
from durin_header_tool.model.function_signature import synthetic_function_declaration
from durin_header_tool.parser.annotation_rewriter import _AnnotationUses, _make_dht_parse_source
from durin_header_tool.parser.preprocessor import parser_definitions, validate_preprocessor_context
from durin_header_tool.parser.source_context import HeaderSourceContext, source_context_for

ExportedSymbols: TypeAlias = dict[str, ExportedSymbolInfo]
PARSER_CONTEXT_VERSION = "target-predefines-v26-function-types"
_FILE_ID_READABLE_PREFIX_LENGTH = 48
_TYPE_DECLARATION_PATTERN = re.compile(r"\b(?:class|struct|enum(?:\s+class)?)\s+([A-Za-z_]\w*)")


_TRIPLES = {
    "Win64": "x86_64-pc-windows-msvc",
    "MacOS": "arm64-apple-macos",
    "Linux": "x86_64-unknown-linux-gnu",
}


def _clang_args(module_name: str) -> list[str]:
    module_config = configs.get_module_config(module_name)
    deps = configs.collect_all_dependent_modules(module_name)
    modules = [module_name, *sorted(deps)]
    args = [
        "-x", "c++",
        "-std=c++23",
        "-ferror-limit=0",
        "-w",
        *(f"-D{name}={value}" for name, value in parser_definitions().items()),
        f"--target={_TRIPLES[configs.ARCH]}",
        "-DFORCEINLINE=inline",
    ]

    for dep_module_name in modules:
        dep_config = configs.get_module_config(dep_module_name)
        args.append(f"-D{dep_config.api_macro}=")
    args.append(f"-D{module_config.api_macro}=")
    return args


def _synthetic_declaration(symbol: ExportedSymbolInfo, symbols=None) -> str:
    parts = symbol.QualifiedName.split("::")
    name = parts[-1]
    namespaces = parts[:-1]
    if symbol.Kind == "enum":
        underlying = symbol.UnderlyingType or "int"
        keyword = "enum class" if symbol.IsScoped else "enum"
        declaration = f"{keyword} {name} : {underlying};"
    else:
        functions = visible_functions(symbol, symbols or {})
        methods = " ".join(synthetic_function_declaration(function) for _, function in functions.values())
        declaration = f"{symbol.Kind} {name} {{ public: {methods} }};"
    for namespace in reversed(namespaces):
        declaration = f"namespace {namespace} {{ {declaration} }}"
    return declaration


def _synthetic_parser_prelude(
    source: str,
    header: str,
    exported_symbols: ExportedSymbols | None,
) -> str:
    declared_names = set(_TYPE_DECLARATION_PATTERN.findall(source))
    lines = [
        f"// DHT parser context {PARSER_CONTEXT_VERSION}",
        "namespace std { class string {}; template<class T> class vector {}; "
        "template<class K, class V> class unordered_map {}; }",
        "namespace Durin {",
        "using int8 = signed char; using int16 = short; using int32 = int; using int64 = long long;",
        "using uint8 = unsigned char; using uint16 = unsigned short; using uint32 = unsigned int; "
        "using uint64 = unsigned long long;",
        "class FName {}; struct FGuid {}; class FObjectInitializer {}; class FByteBuffer {};",
        "template<class T> class TObjectPtr {}; template<class T> class TSoftObjectPtr {};",
        "template<class T> class TWeakObjectPtr {};",
        "}",
    ]
    # Method schemas may refer to types sorted after their declaring class, or
    # types authored in the current header. Declare identities before methods.
    for symbol in sorted((exported_symbols or {}).values(), key=lambda item: item.QualifiedName):
        if symbol.Kind == "enum":
            if symbol.Header != header and symbol.ShortName not in declared_names:
                lines.append(_synthetic_declaration(symbol, exported_symbols))
            continue
        parts = symbol.QualifiedName.split("::")
        declaration = f"{symbol.Kind} {parts[-1]};"
        for namespace in reversed(parts[:-1]):
            declaration = f"namespace {namespace} {{ {declaration} }}"
        lines.append(declaration)
    for symbol in sorted((exported_symbols or {}).values(), key=lambda item: item.QualifiedName):
        if symbol.Kind == "enum" or symbol.Header == header or symbol.ShortName in declared_names:
            continue
        lines.append(_synthetic_declaration(symbol, exported_symbols))
    return "\n".join(lines) + "\n"


def _include_path_for_header(header: str) -> str:
    include_path = Path(header.replace("\\", "/")).as_posix()
    if include_path.startswith("Public/"):
        include_path = include_path[len("Public/"):]
    elif include_path.startswith("Private/"):
        include_path = include_path[len("Private/"):]
    return include_path


def _file_id_for_header(module_name: str, header: str) -> str:
    include_path = _include_path_for_header(header)
    identity = f"{module_name}\0{include_path}".encode("utf-8")
    digest = hashlib.sha256(identity).hexdigest()[:32]
    readable_path = re.sub(r"[^A-Za-z0-9]+", "_", include_path).strip("_")
    readable_path = readable_path[:_FILE_ID_READABLE_PREFIX_LENGTH] or "Header"
    return f"FID_DURIN_{module_name}_{readable_path}_{digest}"


def _parse_translation_unit(
    module_name: str,
    header: str,
    header_path: Path,
    source: str,
    exported_symbols: ExportedSymbols | None = None,
    *,
    context: HeaderSourceContext | None = None,
) -> tuple[clang.cindex.TranslationUnit, _AnnotationUses]:
    context = source_context_for(source, context)
    directives = validate_preprocessor_context(source, context=context)
    # A locally defined macro can expand to a declaration prefix such as static.
    local_macros = {name[0] for _, _, kind, payload in directives
                    if kind == "define" and (name := re.match(r"\w+", payload))}
    parsed_source, uses = _make_dht_parse_source(
        source, context=context, local_macros=local_macros,
    )
    index = clang.cindex.Index.create()
    prelude_path = header_path.parent / f".__dht_prelude_{header_path.stem}.h"
    unsaved_files = [
        (str(header_path), parsed_source),
        (str(prelude_path), _synthetic_parser_prelude(source, header, exported_symbols)),
    ]
    translation_unit = index.parse(
        str(header_path),
        args=[*_clang_args(module_name), "-include", str(prelude_path)],
        unsaved_files=unsaved_files,
        options=(clang.cindex.TranslationUnit.PARSE_SKIP_FUNCTION_BODIES
                 | clang.cindex.TranslationUnit.PARSE_DETAILED_PROCESSING_RECORD),
    )
    return translation_unit, uses


class _SourceRangeList(ctypes.Structure):
    _fields_ = [("count", ctypes.c_uint), ("ranges", ctypes.POINTER(clang.cindex.SourceRange))]


def _skipped_source_lines(tu: clang.cindex.TranslationUnit, header_path: Path) -> set[int]:
    # Python's libclang bindings do not expose this C API. Ask Clang rather than
    # duplicating its preprocessor expression/define semantics in source recovery.
    lib = clang.cindex.conf.lib
    get_ranges = lib.clang_getSkippedRanges
    get_ranges.argtypes = [clang.cindex.TranslationUnit, clang.cindex.File]
    get_ranges.restype = ctypes.POINTER(_SourceRangeList)
    dispose = lib.clang_disposeSourceRangeList
    dispose.argtypes = [ctypes.POINTER(_SourceRangeList)]
    dispose.restype = None
    ranges = get_ranges(tu, tu.get_file(str(header_path)))
    skipped: set[int] = set()
    if ranges:
        try:
            for index in range(ranges.contents.count):
                span = ranges.contents.ranges[index]
                skipped.update(range(span.start.line, span.end.line + 1))
        finally:
            dispose(ranges)
    return skipped
