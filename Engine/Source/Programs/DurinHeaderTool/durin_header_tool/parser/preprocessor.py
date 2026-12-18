import re

from durin_header_tool import config as configs
from durin_header_tool.parser.source_context import HeaderSourceContext, source_context_for


TARGET_MACROS = {
    "Win64": {"_MSC_VER": 1930, "_WIN32": 1, "_WIN64": 1},
    "MacOS": {"__APPLE__": 1, "__MACH__": 1, "__arm64__": 1, "__aarch64__": 1},
    "Linux": {"__linux__": 1, "__x86_64__": 1},
}


KNOWN_MACROS = {
    "_DHT_PARSER", "_DHT_EXPORTS_PARSER", "DURIN_WITH_EDITOR", "DURIN_WITH_EDITORONLY_DATA", "NDEBUG",
    *(name for target in TARGET_MACROS.values() for name in target),
}


def parser_definitions() -> dict[str, int]:
    variant = configs.get_runtime_variant_config("Engine", configs.RUNTIME_VARIANT)
    if variant is None:
        raise ValueError(f"unsupported runtime variant '{configs.RUNTIME_VARIANT}'")

    return {
        **TARGET_MACROS[configs.ARCH],
        "_DHT_PARSER": 1,
        "NDEBUG": 1,
        "DURIN_WITH_EDITOR": int(variant.with_editor),
        "DURIN_WITH_EDITORONLY_DATA": int(variant.with_editor_only_data),
    }


def validate_preprocessor_context(
    source: str, *, context: HeaderSourceContext | None = None,
) -> list[tuple[int, int, str, str]]:
    """Validate every dependency and return directive spans with comments stripped."""
    directives = []
    locally_defined: set[str] = set()
    scanner = source_context_for(source, context).scanner
    offset = 0
    for line_number, line in enumerate(source.splitlines(keepends=True), start=1):
        line_start = offset
        offset += len(line)
        if "#" not in line:
            continue
        # Comments are whitespace before a directive as well as inside its
        # condition. Keep offsets intact so the original lexical states also
        # exclude apparent directives inside multiline string literals.
        uncommented = "".join(
            " " if scanner.is_comment_position(line_start + index) else character
            for index, character in enumerate(line)
        )
        directive = re.match(r"\s*(#)\s*(define|undef|ifdef|ifndef|if|elif|elifdef|elifndef|else|endif)\b(.*)", uncommented)
        if not directive or not scanner.is_code_position(line_start + directive.start(1)):
            continue
        kind = directive.group(2)
        directives.append((line_start, offset, kind, directive.group(3).strip()))
        if kind in ("elifdef", "elifndef", "else", "endif"):
            continue
        payload_start = line_start + directive.start(3)
        payload = "".join(
            character if scanner.is_code_position(payload_start + index) else " "
            for index, character in enumerate(directive.group(3))
        ).strip()
        if kind == "define":
            name = re.match(r"([A-Za-z_]\w*)", payload)
            if name:
                locally_defined.add(name.group(1))
            continue
        if kind == "undef":
            name = re.match(r"([A-Za-z_]\w*)", payload)
            if name:
                locally_defined.discard(name.group(1))
            continue
        if kind in ("ifdef", "ifndef"):
            identifiers = [payload]
        else:
            expression = re.sub(r"defined\s*(?:\(\s*([A-Za-z_]\w*)\s*\)|\s+([A-Za-z_]\w*))", r"\1\2", payload)
            identifiers = re.findall(r"\b[A-Za-z_]\w*\b", expression)
        unknown = sorted({
            identifier
            for identifier in identifiers
            if identifier not in KNOWN_MACROS
            and identifier not in locally_defined
            and identifier not in {"true", "false"}
        })
        if unknown:
            raise ValueError(
                f"preprocessor condition at line {line_number}: unsupported non-hermetic "
                f"macro dependency '{unknown[0]}'"
            )
    return directives
