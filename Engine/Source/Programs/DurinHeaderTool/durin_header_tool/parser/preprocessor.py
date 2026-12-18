from dataclasses import dataclass
import re

from durin_header_tool import config as configs
from durin_header_tool.parser.annotation_parser import _MARKER
from durin_header_tool.parser.source_context import HeaderSourceContext


_KNOWN = {"_DHT_PARSER", "_DHT_EXPORTS_PARSER", "DURIN_WITH_EDITOR", "DURIN_WITH_EDITORONLY_DATA", "NDEBUG"}


def parser_definitions() -> dict[str, int]:
    variant = configs.get_runtime_variant_config("Engine", configs.RUNTIME_VARIANT)
    if variant is None:
        raise ValueError(f"unsupported runtime variant '{configs.RUNTIME_VARIANT}'")

    return {
        "_DHT_PARSER": 1,
        "NDEBUG": 1,
        "DURIN_WITH_EDITOR": int(variant.with_editor),
        "DURIN_WITH_EDITORONLY_DATA": int(variant.with_editor_only_data),
    }


def _directives(context):
    source, scanner = context.source, context.scanner
    directives = []
    offset = 0
    for line in source.splitlines(keepends=True):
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
    return directives


def _condition(kind, text, definitions):
    """None means that neither branch can supply reflection declarations."""
    if kind in ("ifdef", "ifndef"):
        if text in _KNOWN:
            return (text in definitions) == (kind == "ifdef")
        return None
    value = text.removeprefix("!").strip()
    if value in ("0", "1"):
        selected = value == "1"
    elif value in _KNOWN:
        selected = bool(definitions.get(value))
    else:
        match = re.fullmatch(r"defined(?:\s*\(\s*(\w+)\s*\)|\s+(\w+))", value)
        if not match or (match[1] or match[2]) not in _KNOWN:
            return None
        selected = (match[1] or match[2]) in definitions
    return selected != text.startswith("!")


@dataclass
class _Branch:
    parent_active: bool
    outer_unknown: str
    taken: bool = False
    saw_else: bool = False


_REFLECTION = re.compile(_MARKER)


def active_source(context: HeaderSourceContext, *, for_export: bool) -> tuple[HeaderSourceContext, set[str]]:
    """Select branches once, preserving source offsets and active local definitions."""
    source = context.source
    directives = _directives(context)
    for continuation in re.finditer(r"\\[ \t]*\n", source):
        if context.scanner.is_code_position(continuation.start()):
            raise ValueError(f"line {context.scanner.line_number(continuation.start())}: continuation")
    if not directives:
        return context, set()

    definitions = parser_definitions()
    if for_export:
        definitions["_DHT_EXPORTS_PARSER"] = 1
    local_macros = set()
    stack = []
    active = True
    unknown = ""
    masked = list(source)
    previous = 0
    for start, end, kind, condition in directives:
        location = f"line {context.scanner.line_number(start)}: #{kind} {condition}"
        if unknown:
            for marker in _REFLECTION.finditer(source, previous, start):
                if context.scanner.is_code_position(marker.start()):
                    line = context.scanner.line_number(marker.start())
                    raise ValueError(f"{unknown}: unsupported DHT condition controls {marker.group()} at line {line}")
        if active and kind in ("define", "undef"):
            name = re.match(r"[A-Za-z_]\w*", condition)
            if not name or name[0] in _KNOWN:
                raise ValueError(location)
            if kind == "define":
                local_macros.add(name[0])
        # Mask definitions too: a macro body cannot introduce a reflected declaration.
        # Preserve lexical comment boundaries across masked lines.
        for index in range(start if active else previous, end):
            if source[index] != "\n" and not context.scanner.is_comment_position(index):
                masked[index] = " "
        previous = end
        if kind in ("define", "undef"):
            continue
        if kind in ("if", "ifdef", "ifndef"):
            stack.append(_Branch(active, unknown))
        elif kind in ("elif", "else") and stack and not stack[-1].saw_else:
            branch = stack[-1]
            # A taken or unknown branch also rules out selecting its alternatives.
            branch.taken |= active
            active = branch.parent_active and not branch.taken and not unknown
            if kind == "else":
                branch.saw_else = True
                if condition:
                    raise ValueError(location)
                continue
        elif kind == "endif" and stack and not condition:
            branch = stack.pop()
            active, unknown = branch.parent_active, branch.outer_unknown
            continue
        else:
            raise ValueError(location)
        if active:
            selected = _condition(kind, condition, definitions)
            if selected is None:
                unknown = location
            active = bool(selected)
    if stack:
        raise ValueError(f"{location}: missing #endif")
    text = "".join(masked)
    return (context if text == source else HeaderSourceContext(text)), local_macros
