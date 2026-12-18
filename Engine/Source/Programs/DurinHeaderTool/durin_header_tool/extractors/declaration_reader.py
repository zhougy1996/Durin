"""Read the symbol projection of explicitly marked declarations."""
import re

from durin_header_tool import config
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.function_signature import FunctionSignature
from durin_header_tool.model.reflection_info import NamespaceSegment
from durin_header_tool.parser.annotation_rewriter import MACRO_CALL, skip_trivia, standalone_macro_end
from durin_header_tool.parser.preprocessor import KNOWN_MACROS, parser_definitions, validate_preprocessor_context
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.function_type import parse_function_type
from durin_header_tool.parser.source_context import HeaderSourceContext


EXPORT_GRAMMAR_VERSION = 1
_NAME = r"[A-Za-z_]\w*"
_PATH = rf"{_NAME}(?:::{_NAME})*"
_TOKEN = re.compile(
    r"#|[{}()[\]]|\b(?:(?:inline\s+)?namespace|DCLASS|DSTRUCT|DENUM|DMETA|DPROPERTY|DFUNCTION|GENERATED_BODY)\b"
    + "|" + MACRO_CALL
)
_NAMESPACE = re.compile(rf"\s+({_PATH})\s*\{{")
_DIRECTIVE = re.compile(r'[ \t]*(?:pragma[ \t]+once|include[ \t]*(?:<[^>\n]+>|"[^"\n]+"))[ \t]*(?=\n|$)')
_OPEN = re.compile(r"\s*\(")
_TERMINATOR = re.compile(r"\s*;")
_ACCESS = r"(?:(?:virtual|public|protected|private)\s+)+"
_BASE = rf"(?:unsigned\s+char|(?:::)?{_PATH})"
_TYPE = re.compile(
    rf"(class|struct|enum(?:\s+(?:class|struct))?)\s+(?:({_NAME}_API)\s+)?({_NAME})"
    rf"\s*(final\b)?\s*(?::\s*({_ACCESS})?({_BASE})\s*"
    rf"(,[^{{;}}]*)?)?\{{"
)
_INTEGER = re.compile(r"u?int(?:8|16|32|64)")
_CLOSE = {"{": "}", "(": ")", "[": "]"}


class UnsupportedDeclaration(ValueError):
    pass


def _after_marker(context, marker):
    opening = _OPEN.match(context.source, marker.end())
    end = context.scanner.find_matching_parenthesis(opening.end() - 1) if opening else None
    if end is None:
        raise UnsupportedDeclaration("annotation")
    return end + 1


def _declaration(context, marker, path, api, header):
    source, scanner = context.source, context.scanner
    macro = marker.group()
    start = skip_trivia(context, _after_marker(context, marker))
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
        if base in ("int", "unsigned char") or (base and _INTEGER.fullmatch(base) and path and path[0].name == "Durin"):
            symbol.UnderlyingType = base
        elif not base and symbol.IsScoped:
            symbol.UnderlyingType = "int"
        else:
            raise UnsupportedDeclaration(f"unsupported underlying type for enum {name}")
    return symbol, end


# Capture the whole spelling. The shared parser owns template names, arity and depth.
_VALUE_SPELLING = rf"(?:::)?{_PATH}(?:\s*<[\w\s:,*<>]+>)?(?:\s*\*)?"
_METHOD = re.compile(rf"\s*(?:({_NAME}_API)\s+)?(virtual\s+)?({_VALUE_SPELLING})\s+({_NAME})\s*\(")
_SUFFIX = re.compile(rf"\s*(const\b)?\s*(?:noexcept\b\s*)?(?:->\s*({_VALUE_SPELLING}))?\s*(override\b)?\s*(final\b)?\s*[;{{]")
_PARAMETER = re.compile(rf"\s*((?:const\s+)?{_VALUE_SPELLING}(?:\s+const)?(?:\s*&)?)\s+{_NAME}\s*")


def _function(context, marker, start, symbol, opening, boundary):
    source, scanner = context.source, context.scanner
    before = marker.start() - 1
    while before > opening and (source[before].isspace() or scanner.is_comment_position(before)):
        before -= 1
    if before >= boundary and source[before] not in "{;:}":
        raise UnsupportedDeclaration("method prefix")
    head = _METHOD.match(source, start)
    if not head or (head[1] and head[1] != symbol.API):
        raise UnsupportedDeclaration("function")
    _, virtual, prefix, name = head.groups()
    if name == symbol.ShortName:
        raise UnsupportedDeclaration("DFUNCTION requires a supported method")
    if any(f["Name"] == name for f in symbol.Functions):
        raise UnsupportedDeclaration(f"duplicate DFUNCTION {name}")
    close = scanner.find_matching_parenthesis(head.end() - 1)
    tail = _SUFFIX.match(source, close + 1) if close else None
    if not tail or bool(tail[2]) != (prefix.strip() == "auto"):
        raise UnsupportedDeclaration("function")
    const, trailing, override, final = tail.groups()

    def value(text, reference):
        tokens = re.findall(r"::|\w+|\S", text)
        # An unnamed multiword type can otherwise look like a type and a name.
        if {"unsigned", "signed", "long", "short", "class", "struct", "enum", "typename"} & set(tokens):
            raise UnsupportedDeclaration("function type")
        result = parse_function_type(tokens, allow_reference=reference, allow_unknown=True)
        if not result:
            raise UnsupportedDeclaration("function type")
        return result

    parameters = []
    for argument in CppSourceScanner(source[head.end():close]).split_function_parameters():
        declaration, equals, default = argument.partition("=")
        param = _PARAMETER.fullmatch(declaration)
        if not param or (equals and not default.strip()):
            raise UnsupportedDeclaration("parameter")
        parameters.append(value(param[1], True))
    result, _ = value(trailing or prefix, False)
    signature = FunctionSignature(bool(const), result, tuple(parameters))
    if not signature.valid(unresolved=True):
        raise UnsupportedDeclaration("function type")
    return {"Name": name, "Line": scanner.line_number(head.start(4)), "Signature": signature,
            "Virtual": bool(virtual or override or final), "Final": bool(final)}


def _read_members(context, symbol, opening, closing):
    source, scanner = context.source, context.scanner
    boundary = position = opening + 1
    depth = 0
    while marker := _TOKEN.search(source, position, closing):
        position = marker.end()
        if not scanner.is_code_position(marker.start()):
            continue
        name = marker.group()
        if name in _CLOSE:
            depth += 1
        elif name in _CLOSE.values():
            depth -= 1
        elif name == "namespace":
            continue
        elif marker["call"] and depth == 0 and symbol.Kind != "enum":
            end = standalone_macro_end(context, marker)
            if end is not None:
                boundary = position = end
        elif name in ("GENERATED_BODY", "DPROPERTY", "DMETA"):
            position = _after_marker(context, marker)
            if name == "GENERATED_BODY":
                boundary = position
        elif name == "DFUNCTION" and depth == 0 and symbol.Kind == "class":
            position = _after_marker(context, marker)
            try:
                symbol.Functions.append(_function(context, marker, position, symbol, opening, boundary))
            except ValueError as error:
                raise ValueError(f"line {scanner.line_number(marker.start())}: DFUNCTION unsupported native {error}") from error
        elif name == "DFUNCTION" and symbol.Kind == "struct":
            raise UnsupportedDeclaration("DFUNCTION is not supported on DSTRUCT")
        elif not marker["call"]:
            raise UnsupportedDeclaration(f"unexpected nested {name}")


def _read(context, api, header):
    source, scanner = context.source, context.scanner
    symbols = {}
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
                position = _after_marker(context, token)
            elif word in ("DCLASS", "DSTRUCT", "DENUM"):
                if stack and stack[-1][1] is None:
                    raise UnsupportedDeclaration("nested declaration or anonymous namespace")
                symbol, opening = _declaration(context, token, path, api, header)
                if symbol.QualifiedName in symbols:
                    raise UnsupportedDeclaration(f"duplicate {symbol.QualifiedName}")
                closing = scanner.find_matching_brace(opening)
                if closing is None or not _TERMINATOR.match(source, closing + 1):
                    raise UnsupportedDeclaration("unbalanced declaration or missing semicolon")
                _read_members(context, symbol, opening, closing)
                symbols[symbol.QualifiedName] = symbol
                position = closing + 1
            elif not token["call"]:
                raise UnsupportedDeclaration(f"unexpected {word}")
        if stack:
            raise UnsupportedDeclaration("unbalanced declaration or missing semicolon")
    except UnsupportedDeclaration as error:
        raise ValueError(f"line {scanner.line_number(position - 1)}: {error}") from error
    return symbols


def _condition(kind, condition, definitions, location):
    if kind in ("ifdef", "ifndef") and condition in KNOWN_MACROS:
        return (condition in definitions) == (kind == "ifdef")
    if kind in ("if", "elif"):
        expression = condition.removeprefix("!").strip()
        if expression in ("0", "1"):
            value = expression == "1"
        elif expression in KNOWN_MACROS:
            value = bool(definitions.get(expression))
        else:
            match = re.fullmatch(r"defined(?:\s*\(\s*(\w+)\s*\)|\s+(\w+))", expression)
            if not match or (match[1] or match[2]) not in KNOWN_MACROS:
                raise ValueError(f"{location}: unsupported Export condition")
            value = (match[1] or match[2]) in definitions
        return value != condition.startswith("!")
    raise ValueError(f"{location}: unsupported Export condition")


def _active_export_context(context: HeaderSourceContext) -> HeaderSourceContext:
    source = context.source
    directives = validate_preprocessor_context(source, context=context)
    if continuation := re.search(r"\\[ \t]*\n", source):
        raise ValueError(f"line {context.scanner.line_number(continuation.start())}: continuation")
    if not directives:
        return context

    definitions = {**parser_definitions(), "_DHT_EXPORTS_PARSER": 1}
    stack = []
    active = True
    masked = list(source)
    previous = 0
    for start, end, kind, condition in directives:
        # Keep comments intact across directive boundaries and retain line offsets.
        for index in range(start if active else previous, end):
            if source[index] != "\n" and not context.scanner.is_comment_position(index):
                masked[index] = " "
        previous = end
        location = f"line {context.scanner.line_number(start)}: #{kind} {condition}"
        if kind in ("define", "undef"):
            name = re.match(_NAME, condition)
            if not name or name[0] in KNOWN_MACROS:
                raise ValueError(location)
            continue
        if kind in ("if", "ifdef", "ifndef", "elif"):
            selected = _condition(kind, condition, definitions, location)
            if kind == "elif":
                if not stack or stack[-1][2]:
                    raise ValueError(location)
                parent, taken, _ = stack.pop()
            else:
                parent, taken = active, False
            active = parent and not taken and selected
            stack.append((parent, taken or selected, False))
        elif kind == "else" and stack and not condition and not stack[-1][2]:
            parent, taken, _ = stack[-1]
            stack[-1] = (parent, True, True)
            active = parent and not taken
        elif kind == "endif" and stack and not condition:
            active, _, _ = stack.pop()
        else:
            raise ValueError(location)
    if stack:
        raise ValueError(f"{location}: missing #endif")
    return HeaderSourceContext("".join(masked))


def read_declarations(module: str, header: str) -> dict[str, ExportedSymbolInfo]:
    cfg = config.get_module_config(module)
    source = (cfg.module_dir / header).read_text(encoding="utf-8")
    try:
        context = _active_export_context(HeaderSourceContext(source))
        return _read(context, cfg.api_macro, header)
    except ValueError as error:
        raise ValueError(f"{header}: {error}") from error
