"""Read source-owned declarations shared by Export and Reflection."""
import re

from durin_header_tool import config
from durin_header_tool.parser.preprocessor import active_source
from durin_header_tool.model.source import (
    Alias, Declaration, Enumerator, Field, MemberMarker, SourceHeader, SourceNamespace,
)
from durin_header_tool.parser.annotation_parser import MACRO_CALL, read_annotations, skip_trivia, standalone_macro_end
from durin_header_tool.parser.method_reader import read_head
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


_USING = re.compile(r"using\s+(\w+)\s*=\s*([^;{}]+);")
_TYPEDEF = re.compile(r"typedef\s+([^;{}]+?)\s+(\w+)\s*;")


def _alias(context, token, scope):
    using = token.group() == "using"
    match = (_USING if using else _TYPEDEF).match(context.source, token.start())
    if not match:
        return None
    name, target = match.groups() if using else reversed(match.groups())
    start, end = match.span(2 if using else 1)
    if "/" in target:
        target = "".join(" " if context.scanner.is_comment_position(i) else context.source[i]
                         for i in range(start, end))
    return Alias(f"{scope}::{name}" if scope else name, token.start(), target.strip())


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
    qualified_name = f"{namespace}::{name}" if path else name
    scoped = False
    underlying = ""
    if kind == "class":
        if tag not in ("class", "struct"):
            raise UnsupportedDeclaration("base")
        if base and not re.fullmatch(rf"(?:::)?{_PATH}", base):
            raise UnsupportedDeclaration("invalid class base")
    elif kind == "struct":
        # Native struct bases have no entry in the reflected class chain.
        if tag != "struct":
            raise UnsupportedDeclaration("struct")
    else:
        if not tag.startswith("enum") or final or access or secondary:
            raise UnsupportedDeclaration("enum")
        scoped = tag != "enum"
        underlying = base or ("int" if scoped else "")
    closing = scanner.find_matching_brace(end)
    if closing is None or not _TERMINATOR.match(source, closing + 1):
        raise UnsupportedDeclaration("unbalanced declaration or missing semicolon")
    if macro == "DCLASS" and payload == "ExportOnly" and skip_trivia(context, end + 1) != closing:
        raise UnsupportedDeclaration("DCLASS(ExportOnly) requires an empty mirror body")
    members, heads, generated = _read_members(context, header, kind, qualified_name, name, api, end, closing, on_alias, local_macros)
    functions = tuple(m for m in members if m.name == "DFUNCTION")
    fields = ()
    enumerators = ()
    syntax_error = ""
    try:
        if kind == "enum":
            enumerators = tuple(_read_enumerators(context, header, members, end, closing))
        else:
            fields = tuple(_read_fields(context, members, closing))
    except ValueError as error:
        # Only Reflection consumes field and enumerator syntax.
        syntax_error = str(error)
    return Declaration(kind, name, path, (base or "") if kind == "class" else "", scoped, underlying,
                       end, closing, scanner.line_number(end), functions, tuple(heads), generated,
                       marker.start(), enumerators, fields, syntax_error)


def _read_members(context, header, kind, qualified_name, owner, api, opening, closing, on_alias, local_macros):
    source, scanner = context.source, context.scanner
    position = opening + 1
    depth = 0
    members = []
    heads = []
    start = position
    local_end = None
    generated = 0
    while marker := _MEMBER_TOKEN.search(source, position, closing):
        position = marker.end()
        if not scanner.is_code_position(marker.start()):
            continue
        name = marker.group()
        if depth == 0 and name in (";", "{") and kind == "class":
            marked = bool(members and members[-1].name == "DFUNCTION" and members[-1].end == start)
            if head := read_head(context, owner, api, start, marker.start(), marked):
                heads.append(head)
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
            if depth == 0:
                on_alias(marker, qualified_name)
        elif name == "namespace":
            continue
        elif marker["call"] and depth == 0 and kind != "enum":
            end = standalone_macro_end(context, marker)
            if end is not None:
                if name in local_macros:
                    local_end = end
                start = position = end
        elif name in ("GENERATED_BODY", "DPROPERTY", "DMETA", "DFUNCTION"):
            if name == "DFUNCTION" and kind != "class":
                raise ValueError(f"{header}: line {scanner.line_number(marker.start())}: "
                                 f"DFUNCTION is not supported on D{kind.upper()}")
            if kind == "enum" and name in ("DPROPERTY", "GENERATED_BODY"):
                raise UnsupportedDeclaration(f"{name} is not supported on DENUM")
            position = _after_marker(context, marker)
            if depth == 0:
                invalid_prefix = skip_trivia(context, start) != marker.start()
                members.append(MemberMarker(name, marker.start(), position, invalid_prefix, start == local_end,
                                            scanner.line_number(marker.start())))
                start = position
                if name == "GENERATED_BODY":
                    if generated:
                        raise UnsupportedDeclaration(f"duplicate GENERATED_BODY in {qualified_name}")
                    generated = scanner.line_number(marker.start())
            elif name == "DFUNCTION":
                raise UnsupportedDeclaration("unexpected nested DFUNCTION")
        elif not marker["call"]:
            raise UnsupportedDeclaration(f"unexpected nested {name}")
    return members, heads, generated


def read_source(module: str, header: str) -> SourceHeader:
    cfg = config.get_module_config(module)
    source = (cfg.module_dir / header).read_text(encoding="utf-8")
    try:
        context, local_macros = active_source(HeaderSourceContext(source))
    except ValueError as error:
        raise ValueError(f"{header}: {error}") from error
    return read_declarations(context, cfg.api_macro, header, local_macros=local_macros)


def read_declarations(
    context: HeaderSourceContext, api: str, header: str, *, local_macros=(),
) -> SourceHeader:
    aliases = []

    def on_alias(token, scope):
        if alias := _alias(context, token, scope):
            aliases.append(alias)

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
                if not stack or stack[-1][1] is not None:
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
                path += tuple(SourceNamespace(n, word.startswith("inline")) for n in match[1].split("::"))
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
                key = declaration.qualified_name
                if key in declarations:
                    raise UnsupportedDeclaration(f"duplicate {key}")
                declarations[key] = declaration
                position = declaration.closing + 1
            elif not token["call"]:
                raise UnsupportedDeclaration(f"unexpected {word}")
        if stack:
            raise UnsupportedDeclaration("unbalanced declaration or missing semicolon")
    except UnsupportedDeclaration as error:
        raise ValueError(f"{header}: line {scanner.line_number(position - 1)}: {error}") from error
    return SourceHeader(header, api, tuple(declarations.values()), tuple(aliases), tuple(read_annotations(context)))


_ENUMERATOR = re.compile(_NAME)


def _read_enumerators(context, header, members, opening, closing):
    """Read names and attached DMETA markers. Leave initializer values to C++."""
    source, scanner = context.source, context.scanner
    markers = {m.offset: m for m in members if m.name == "DMETA"}
    position = skip_trivia(context, opening + 1)
    while position < closing:
        name = _ENUMERATOR.match(source, position)
        if not name or not scanner.is_code_position(position) or position in markers:
            raise ValueError(f"{header}:{scanner.line_number(position)}: expected enumerator")
        position = skip_trivia(context, name.end())
        marker = markers.get(position)
        if marker:
            position = skip_trivia(context, marker.end)
        if source[position] == "=":
            position = skip_trivia(context, position + 1)
            if position == closing or source[position] == ",":
                raise ValueError(f"{header}:{scanner.line_number(position)}: empty enum initializer")
            while position < closing:
                if scanner.is_code_position(position):
                    if source[position] == ",":
                        break
                    if source[position] in _CLOSE:
                        position = scanner.find_matching_delimiter(position)
                position += 1
        if position != closing and source[position] != ",":
            raise ValueError(f"{header}:{scanner.line_number(position)}: expected ',' after {name[0]}")
        yield Enumerator(name[0], marker.offset if marker else None)
        position = skip_trivia(context, position + 1)


_FIELD = re.compile(
    r"\s*(?:(?:public|private|protected)\s*:\s*)?(.+?)(?:\s+|(?<=\*))([A-Za-z_]\w*)"
    r"(?:\s*\[\s*([^\]]+)\s*\])?\s*(?:=.*|\{.*\})?", re.DOTALL,
)


def _field_end(scanner, start: int, limit: int, line: int) -> int:
    # Skip balanced initializers, including lambdas with internal semicolons.
    stop = start
    initializer = False
    while stop < limit:
        ch = scanner.source[stop]
        if scanner.is_code_position(stop):
            if ch == ";":
                return stop
            if ch in "({[":
                close = scanner.find_matching_delimiter(stop)
                if close is None or close >= limit:
                    raise ValueError(f"DPROPERTY at line {line}: unbalanced field declaration")
                stop = close
            elif ch == "=":
                initializer = True
            elif initializer and ch == ",":
                raise ValueError(f"DPROPERTY at line {line}: expected a single named field")
        stop += 1
    raise ValueError(f"DPROPERTY at line {line}: missing field terminator")


def _read_fields(context, members, closing):
    source, scanner = context.source, context.scanner
    for index, member in enumerate(members):
        if member.name != "DPROPERTY":
            continue
        following = index + 1
        limit = (members[following].offset
                 if following < len(members) else closing)
        start = member.end
        stop = _field_end(scanner, start, limit, member.line)
        text = "".join(" " if scanner.is_comment_position(i) else source[i] for i in range(start, stop))
        match = _FIELD.fullmatch(text)
        if not match:
            raise ValueError(f"DPROPERTY at line {member.line}: expected a single named field")
        spelling, name, extent = match.groups()
        yield Field(member.offset, scanner.line_number(start + match.start(2)), name,
                    spelling.strip(), (extent or "1").strip())
