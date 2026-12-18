"""Read simple export declarations. Unsupported syntax defers the entire header to Clang."""
import re

from durin_header_tool import config
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.function_signature import FunctionSignature
from durin_header_tool.model.reflection_info import NamespaceSegment
from durin_header_tool.parser.clang_context import _validate_preprocessor_context
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.function_parser import _value_type
from durin_header_tool.parser.source_context import HeaderSourceContext


_NAME = r"[A-Za-z_]\w*"
_PATH = rf"{_NAME}(?:::{_NAME})*"
_TOKEN = re.compile(
    r"#|[{}()[\]]|\b(?:(?:inline\s+)?namespace|DCLASS|DSTRUCT|DENUM|DMETA|DPROPERTY|DFUNCTION)\b"
    r"|\b[A-Z][A-Z_0-9]+(?=\s*\()"
)
_NAMESPACE = re.compile(rf"\s+({_PATH})\s*\{{")
_DIRECTIVE = re.compile(r'[ \t]*(?:pragma[ \t]+once|include[ \t]*(?:<[^>\n]+>|"[^"\n]+"))[ \t]*(?=\n|$)')
_OPEN = re.compile(r"\s*\(")
_TERMINATOR = re.compile(r"\s*;")
_TYPE = re.compile(
    rf"\s*(class|struct|enum(?:\s+(?:class|struct))?)\s+(?:({_NAME}_API)\s+)?({_NAME})"
    rf"\s*(final\b)?\s*(?::\s*(?:(public|protected|private)\s+)?({_PATH})\s*)?\{{"
)
_INTEGER = re.compile(r"u?int(?:8|16|32|64)")
_CLOSE = {"{": "}", "(": ")", "[": "]"}


class UnsupportedDeclaration(Exception):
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
    start = _after_marker(context, marker)
    match = _TYPE.match(source, start)
    if not match:
        raise UnsupportedDeclaration("declaration")
    tag, api_token, name, final, access, base = match.groups()
    kind = macro[1:].lower()
    if api_token and api_token != api:
        raise UnsupportedDeclaration("api")
    namespace = "::".join(segment.name for segment in path)
    symbol = ExportedSymbolInfo(kind, name, namespace, f"{namespace}::{name}" if path else name,
                                header, api, path)
    if kind == "class":
        if tag not in ("class", "struct") or scanner.line_number(match.end() - 1) - scanner.line_number(match.start(3)) > 5:
            raise UnsupportedDeclaration("base")
        symbol.BaseQualifiedName = base or ""
    elif kind == "struct":
        if tag != "struct" or base:
            raise UnsupportedDeclaration("struct")
    else:
        if not tag.startswith("enum") or final or access:
            raise UnsupportedDeclaration("enum")
        symbol.IsScoped = tag != "enum"
        if base == "int" or (base and _INTEGER.fullmatch(base) and path and path[0].name == "Durin"):
            symbol.UnderlyingType = base
        elif not base and symbol.IsScoped:
            symbol.UnderlyingType = "int"
        else:
            raise UnsupportedDeclaration("underlying")
    return symbol, match.end() - 1


_RETURN = rf"{_PATH}\s*\*?"
_METHOD = re.compile(rf"\s*(?:({_NAME}_API)\s+)?(virtual\s+)?({_RETURN})\s+({_NAME})\s*\(")
_SUFFIX = re.compile(rf"\s*(const\b)?\s*(?:->\s*({_RETURN}))?\s*(override\b)?\s*(final\b)?\s*;")
_PARAMETER = re.compile(rf"\s*((?:const\s+)?{_PATH}\s*[*&]?)\s+{_NAME}\s*")


def _function(context, marker, start, symbol, opening, closing):
    source, scanner = context.source, context.scanner
    before = marker.start() - 1
    while before > opening and (source[before].isspace() or scanner.is_comment_position(before)):
        before -= 1
    if source[before] not in "{;:}" and not source[:before + 1].endswith("GENERATED_BODY()"):
        raise UnsupportedDeclaration("method prefix")
    head = _METHOD.match(source, start)
    if not head or (head[1] and head[1] != symbol.API):
        raise UnsupportedDeclaration("function")
    _, virtual, prefix, name = head.groups()
    occurrences = re.compile(rf"\b{name}\b").finditer(source, opening, closing)
    if name == symbol.ShortName or sum(scanner.is_code_position(m.start()) for m in occurrences) != 1:
        raise UnsupportedDeclaration("overload")
    close = scanner.find_matching_parenthesis(head.end() - 1)
    tail = _SUFFIX.match(source, close + 1) if close else None
    if not tail or bool(tail[2]) != (prefix.strip() == "auto"):
        raise UnsupportedDeclaration("function")
    const, trailing, override, final = tail.groups()

    def value(text, reference):
        tokens = re.findall(r"::|\w+|[*&]", text)
        # An unnamed multiword type can otherwise look like a type and a name.
        if {"unsigned", "signed", "long", "short", "class", "struct", "enum", "typename"} & set(tokens):
            raise UnsupportedDeclaration("function type")
        result = _value_type(tokens, allow_reference=reference, allow_unknown=True)
        if not result:
            raise UnsupportedDeclaration("function type")
        return result

    parameters = []
    for argument in CppSourceScanner(source[head.end():close]).split_macro_arguments():
        declaration, equals, default = argument.partition("=")
        param = _PARAMETER.fullmatch(declaration)
        if not param or (equals and (not default.strip() or "<" in default or ">" in default)):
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
    position = opening + 1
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
        elif name in ("GENERATED_BODY", "DPROPERTY", "DMETA"):
            position = _after_marker(context, marker)
        elif name == "DFUNCTION" and depth == 0 and symbol.Kind == "class":
            position = _after_marker(context, marker)
            symbol.Functions.append(_function(context, marker, position, symbol, opening, closing))
        else:
            raise UnsupportedDeclaration("nested or macro")


def _read(context, api, header):
    source, scanner = context.source, context.scanner
    if "\\\n" in source:
        raise UnsupportedDeclaration("continuation")
    symbols = {}
    short_names = set()
    path = ()
    stack = []
    position = 0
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
                raise UnsupportedDeclaration("balance")
            _, previous = stack.pop()
            if previous is not None:
                path = previous
        elif word.endswith("namespace"):
            match = _NAMESPACE.match(source, position)
            if not match or (stack and stack[-1][1] is None):
                raise UnsupportedDeclaration("namespace")
            stack.append(("}", path))
            if word.startswith("inline") and "::" in match[1]:
                raise UnsupportedDeclaration("namespace")
            path += tuple(NamespaceSegment(n, word.startswith("inline")) for n in match[1].split("::"))
            position = match.end()
        elif word in ("DPROPERTY", "DMETA"):
            position = _after_marker(context, token)
        elif word in ("DCLASS", "DSTRUCT", "DENUM"):
            if stack and stack[-1][1] is None:
                raise UnsupportedDeclaration("nested")
            symbol, opening = _declaration(context, token, path, api, header)
            # Source recovery in the reference parser also uses short names.
            if symbol.ShortName in short_names:
                raise UnsupportedDeclaration("duplicate")
            short_names.add(symbol.ShortName)
            closing = scanner.find_matching_brace(opening)
            if closing is None or not _TERMINATOR.match(source, closing + 1):
                raise UnsupportedDeclaration("balance")
            _read_members(context, symbol, opening, closing)
            symbols[symbol.QualifiedName] = symbol
            position = closing + 1
        else:
            raise UnsupportedDeclaration("macro")
    if stack:
        raise UnsupportedDeclaration("balance")
    return symbols


def read_declarations(module: str, header: str) -> dict[str, ExportedSymbolInfo]:
    """Return a complete raw projection or request the original Clang pass."""
    cfg = config.get_module_config(module)
    source = (cfg.module_dir / header).read_text(encoding="utf-8")
    # Avoid indexing obvious fallback headers twice. The Clang path validates
    # their preprocessor context before constructing a translation unit.
    if re.search(r"^[ \t]*#[ \t]*(?:if|ifdef|ifndef|elif|define|undef)\b", source, re.M):
        raise UnsupportedDeclaration("directive")
    context = HeaderSourceContext(source)
    _validate_preprocessor_context(source, context=context)
    try:
        return _read(context, cfg.api_macro, header)
    except ValueError as exc:
        # Ambiguous argument boundaries need Clang tokenization.
        raise UnsupportedDeclaration("arguments") from exc
