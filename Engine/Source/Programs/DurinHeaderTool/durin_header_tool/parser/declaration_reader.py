"""Read source-owned declarations shared by Export and Reflection."""
from dataclasses import dataclass
import re

from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.reflection_info import NamespaceSegment
from durin_header_tool.parser.annotation_parser import MACRO_CALL, skip_trivia, standalone_macro_end
from durin_header_tool.parser.source_context import HeaderSourceContext


_NAME = r"[A-Za-z_]\w*"
_PATH = rf"{_NAME}(?:::{_NAME})*"
_TOKEN = re.compile(
    r"#|[{}()[\]]|\b(?:(?:inline\s+)?namespace|using|typedef|DCLASS|DSTRUCT|DENUM|DMETA|DPROPERTY|DFUNCTION|GENERATED_BODY)\b"
    + "|" + MACRO_CALL
)
_MEMBER_TOKEN = re.compile(_TOKEN.pattern + r"|;|\b(?:private|protected|public)\s*:(?!:)")
_NAMESPACE = re.compile(rf"\s+({_PATH})\s*\{{")
_DIRECTIVE = re.compile(
    r'[ \t]*(?:define|undef)\b[^\n]*|'
    r'[ \t]*(?:pragma[ \t]+once|include[ \t]*(?:<[^>\n]+>|"[^"\n]+"))[ \t]*(?=\n|$)'
)
_OPEN = re.compile(r"\s*\(")
_TERMINATOR = re.compile(r"\s*;")
_ACCESS = r"(?:(?:virtual|public|protected|private)\s+)+"
_BASE = rf"(?:unsigned\s+char|(?:::)?{_PATH})"
_TYPE = re.compile(
    rf"(class|struct|enum(?:\s+(?:class|struct))?)\s+(?:alignas\s*\(\s*\d+\s*\)\s*)?(?:({_NAME}_API)\s+)?({_NAME})"
    rf"\s*(final\b)?\s*(?::\s*({_ACCESS})?({_BASE})\s*"
    rf"(,[^{{;}}]*)?)?\{{"
)
_CLOSE = {"{": "}", "(": ")", "[": "]"}


@dataclass(frozen=True)
class MemberMarker:
    token: re.Match
    end: int
    boundary: int


@dataclass(frozen=True)
class Declaration:
    symbol: ExportedSymbolInfo
    annotation: str
    bounds: tuple[int, int]
    members: list[MemberMarker]
    member_heads: list[tuple[int, int]]
    generated_body_line: int
    marker_offset: int


class UnsupportedDeclaration(ValueError):
    pass


def _after_marker(context, marker):
    opening = _OPEN.match(context.source, marker.end())
    end = context.scanner.find_matching_parenthesis(opening.end() - 1) if opening else None
    if end is None:
        raise UnsupportedDeclaration("annotation")
    return end + 1


def _declaration(context, marker, path, api, header, on_alias, local_macros):
    source, scanner = context.source, context.scanner
    macro = marker.group()
    after = _after_marker(context, marker)
    payload = source[source.index("(", marker.end()) + 1:after - 1].strip()
    start = skip_trivia(context, after)
    end = scanner.find_next_code_position("{", start)
    if end is None:
        raise UnsupportedDeclaration(f"missing body after {macro}")
    head = source[start:end + 1]
    if "/" in head:
        head = "".join(" " if scanner.is_comment_position(i) else source[i] for i in range(start, end + 1))
    match = _TYPE.fullmatch(head)
    if not match:
        raise UnsupportedDeclaration(f"unsupported {macro} declaration")
    tag, api_token, name, final, access, base, secondary = match.groups()
    kind = macro[1:].lower()
    if api_token and api_token != api:
        raise UnsupportedDeclaration(f"expected {api}, found {api_token}")
    namespace = "::".join(segment.name for segment in path)
    symbol = ExportedSymbolInfo(kind, name, namespace, f"{namespace}::{name}" if path else name,
                                header, api, path)
    if kind == "class":
        if tag not in ("class", "struct"):
            raise UnsupportedDeclaration("base")
        if base and not re.fullmatch(rf"(?:::)?{_PATH}", base):
            raise UnsupportedDeclaration("invalid class base")
        symbol.BaseQualifiedName = base or ""
    elif kind == "struct":
        # Native struct bases have no entry in the reflected class chain.
        if tag != "struct":
            raise UnsupportedDeclaration("struct")
    else:
        if not tag.startswith("enum") or final or access or secondary:
            raise UnsupportedDeclaration("enum")
        symbol.IsScoped = tag != "enum"
        symbol.UnderlyingType = base or ("int" if symbol.IsScoped else "")
    closing = scanner.find_matching_brace(end)
    if closing is None or not _TERMINATOR.match(source, closing + 1):
        raise UnsupportedDeclaration("unbalanced declaration or missing semicolon")
    members, heads, generated = _read_members(context, symbol, end, closing, on_alias, local_macros)
    annotation = f"{macro},{payload}" if payload else macro
    return Declaration(symbol, annotation, (end, closing), members, heads, generated, marker.start())


def _read_members(context, symbol, opening, closing, on_alias, local_macros):
    source, scanner = context.source, context.scanner
    position = opening + 1
    depth = 0
    members = []
    heads = []
    start = position
    generated = 0
    while marker := _MEMBER_TOKEN.search(source, position, closing):
        position = marker.end()
        if not scanner.is_code_position(marker.start()):
            continue
        name = marker.group()
        if depth == 0 and name in (";", "{") and symbol.Kind == "class":
            heads.append((start, marker.start()))
        if name == ";" or name.endswith(":"):
            if depth == 0:
                start = position
        elif name in _CLOSE:
            depth += 1
        elif name in _CLOSE.values():
            depth -= 1
            if depth == 0 and name == "}":
                start = position
        elif name in ("using", "typedef"):
            if depth == 0 and on_alias:
                on_alias(marker, symbol.QualifiedName)
        elif name == "namespace":
            continue
        elif marker["call"] and depth == 0 and symbol.Kind != "enum":
            end = standalone_macro_end(context, marker)
            if end is not None and name not in local_macros:
                start = position = end
        elif name in ("GENERATED_BODY", "DPROPERTY", "DMETA", "DFUNCTION"):
            if symbol.Kind == "enum" and name in ("DPROPERTY", "GENERATED_BODY"):
                raise UnsupportedDeclaration(f"{name} is not supported on DENUM")
            position = _after_marker(context, marker)
            if depth == 0:
                members.append(MemberMarker(marker, position, start))
                start = position
                if name == "GENERATED_BODY":
                    if generated:
                        raise UnsupportedDeclaration(f"duplicate GENERATED_BODY in {symbol.QualifiedName}")
                    generated = scanner.line_number(marker.start())
            elif name == "DFUNCTION":
                raise UnsupportedDeclaration("unexpected nested DFUNCTION")
        elif not marker["call"]:
            raise UnsupportedDeclaration(f"unexpected nested {name}")
    return members, heads, generated


def read_declarations(
    context: HeaderSourceContext, api: str, header: str, *, on_alias=None, local_macros=(),
) -> dict[str, Declaration]:
    source, scanner = context.source, context.scanner
    declarations = {}
    path = ()
    stack = []
    position = 0
    try:
        while token := _TOKEN.search(source, position):
            position = token.end()
            if not scanner.is_code_position(token.start()):
                continue
            word = token.group()
            if word == "#":
                directive = _DIRECTIVE.match(source, position)
                if not directive:
                    raise UnsupportedDeclaration("directive")
                position = directive.end()
            elif word in _CLOSE:
                stack.append((_CLOSE[word], None))
            elif word in _CLOSE.values():
                if not stack or stack[-1][0] != word:
                    raise UnsupportedDeclaration("unbalanced declaration or missing semicolon")
                _, previous = stack.pop()
                if previous is not None:
                    path = previous
            elif word in ("using", "typedef"):
                if on_alias and (not stack or stack[-1][1] is not None):
                    on_alias(token, "::".join(segment.name for segment in path))
            elif word.endswith("namespace"):
                match = _NAMESPACE.match(source, position)
                if not match:
                    continue  # Namespace alias, using directive or anonymous scope.
                if stack and stack[-1][1] is None:
                    raise UnsupportedDeclaration("namespace")
                stack.append(("}", path))
                if word.startswith("inline") and "::" in match[1]:
                    raise UnsupportedDeclaration("namespace")
                path += tuple(NamespaceSegment(n, word.startswith("inline")) for n in match[1].split("::"))
                position = match.end()
            elif token["call"] and (not stack or stack[-1][1] is not None):
                position = standalone_macro_end(context, token) or position
            elif word in ("DPROPERTY", "DMETA"):
                if word == "DPROPERTY" and (not stack or stack[-1][1] is not None):
                    raise UnsupportedDeclaration("DPROPERTY requires a reflected record")
                position = _after_marker(context, token)
            elif word in ("DCLASS", "DSTRUCT", "DENUM"):
                if stack and stack[-1][1] is None:
                    raise UnsupportedDeclaration("reflected type cannot be declared in an anonymous namespace or nested scope")
                declaration = _declaration(context, token, path, api, header, on_alias, local_macros)
                key = declaration.symbol.QualifiedName
                if key in declarations:
                    raise UnsupportedDeclaration(f"duplicate {key}")
                declarations[key] = declaration
                position = declaration.bounds[1] + 1
            elif not token["call"]:
                raise UnsupportedDeclaration(f"unexpected {word}")
        if stack:
            raise UnsupportedDeclaration("unbalanced declaration or missing semicolon")
    except UnsupportedDeclaration as error:
        raise ValueError(f"{header}: line {scanner.line_number(position - 1)}: {error}") from error
    return declarations


_ENUMERATOR = re.compile(_NAME)


def read_enumerators(context: HeaderSourceContext, declaration: Declaration):
    """Read names and attached DMETA markers. Leave initializer values to C++."""
    source, scanner = context.source, context.scanner
    opening, closing = declaration.bounds
    markers = {m.token.start(): m for m in declaration.members if m.token.group() == "DMETA"}
    position = skip_trivia(context, opening + 1)
    while position < closing:
        name = _ENUMERATOR.match(source, position)
        if not name or not scanner.is_code_position(position) or position in markers:
            raise ValueError(f"{declaration.symbol.Header}:{scanner.line_number(position)}: expected enumerator")
        position = skip_trivia(context, name.end())
        marker = markers.get(position)
        if marker:
            position = skip_trivia(context, marker.end)
        if source[position] == "=":
            position = skip_trivia(context, position + 1)
            if position == closing or source[position] == ",":
                raise ValueError(f"{declaration.symbol.Header}:{scanner.line_number(position)}: empty enum initializer")
            while position < closing:
                if scanner.is_code_position(position):
                    if source[position] == ",":
                        break
                    if source[position] in _CLOSE:
                        position = scanner.find_matching_delimiter(position)
                position += 1
        if position != closing and source[position] != ",":
            raise ValueError(f"{declaration.symbol.Header}:{scanner.line_number(position)}: expected ',' after {name[0]}")
        yield name[0], marker
        position = skip_trivia(context, position + 1)
