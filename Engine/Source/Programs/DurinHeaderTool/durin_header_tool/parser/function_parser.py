"""The deliberately small native function signature contract."""
import re

from durin_header_tool.model.export_info import repeated_function_error, visible_functions
from durin_header_tool.model.reflection_info import ReflectedFunctionInfo, ReflectedFunctionParameterInfo
from durin_header_tool.model.function_defaults import reflected_default
from durin_header_tool.parser.annotation_parser import skip_trivia
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.function_type import parse_function_type
from durin_header_tool.resolver.reflection_resolver import resolve_symbol_name


_NAME = r"[A-Za-z_]\w*"
_PATH = rf"(?:::)?{_NAME}(?:::{_NAME})*"
_VALUE = rf"(?:const\s+)?(?:(?:unsigned|signed)\s+)?{_PATH}(?:\s*<[\w\s:,*<>]+>)?(?:\s*\*)?(?:\s+const)?"
_METHOD = re.compile(rf"\s*((?:(?:{_NAME}_API|virtual|inline|constexpr)\s+)*)({_VALUE})\s+({_NAME})\s*\(")
_SUFFIX = re.compile(rf"\s*(const\b)?\s*(?:noexcept\b\s*)?(?:->\s*({_VALUE}))?\s*"
                     r"(override\b)?\s*(final\b)?\s*(=\s*0\s*)?")
_PARAMETER = re.compile(rf"\s*({_VALUE}(?:\s*&)?)\s+({_NAME})\s*")
_DEFAULT_TOKEN = re.compile(r'"(?:\\.|[^"\\])*"|::|(?:\d[\w.\x27]*|\.\d+)(?:(?<=[Ee])[+-]\d+\w*)?|\w+|\S')
_SPECIAL = re.compile(rf"\s*(?:(?:explicit|virtual|inline|constexpr|{_NAME}_API)\s+)*(~\s*)?({_NAME})\s*\(")
_INITIALIZER = re.compile(rf"\s*(?:const\s+)?(?:(?:class|struct)\s+)?(?:::)?(?:Durin::)?FObjectInitializer\b"
                          rf"(?:\s+const)?\s*&?\s*(?:{_NAME})?\s*")


def _head_text(context, start, end):
    text = context.source[start:end]
    if "/" not in text:
        return text
    return "".join(" " if char != "\n" and context.scanner.is_comment_position(i) else char
                   for i, char in enumerate(text, start))


def _method(text, symbol, symbols, line, *, marked):
    """Only Reflection needs resolved identities and only marked methods own defaults."""
    head = _METHOD.match(text)
    if not head:
        raise ValueError("function")
    if head[3] == symbol.ShortName:
        raise ValueError("DFUNCTION requires a supported method")
    modifiers, prefix, name = head.groups()
    modifiers = modifiers.split()
    if any(m.endswith("_API") and m != symbol.API for m in modifiers):
        raise ValueError("method prefix")
    close = CppSourceScanner(text).find_matching_parenthesis(head.end() - 1)
    tail = _SUFFIX.fullmatch(text, close + 1) if close else None
    if not tail or bool(tail[2]) != (prefix == "auto") or (marked and tail[5]):
        raise ValueError("function")
    const, trailing, override, final, _ = tail.groups()

    def value(spelling, reference):
        tokens = re.findall(r"::|\w+|\S", spelling)
        if {"long", "class", "struct", "enum", "typename"} & set(tokens):
            raise ValueError("function type")
        result = parse_function_type(tokens, allow_reference=reference, symbols=symbols,
                                     namespace=symbol.Namespace, allow_unknown=symbols is None)
        if not result or (reference and result[0].kind == "Void"):
            raise ValueError("function type")
        return result

    parameters = []
    for argument in CppSourceScanner(text[head.end():close]).split_function_parameters():
        declaration, equals, default = argument.partition("=")
        param = _PARAMETER.fullmatch(declaration)
        if param and (param[1].strip() == "const" or param[2] in ("const", "int", "short", "char")):
            param = None
        if (not param and marked) or (equals and not default.strip()):
            raise ValueError("parameter")
        spelling, identifier = param.groups() if param else (declaration, "")
        parameter = ReflectedFunctionParameterInfo(identifier, *value(spelling, True))
        if marked and symbols is not None and equals:
            parameter.default_expression = " ".join(_DEFAULT_TOKEN.findall(default))
            parameter.default_value = reflected_default(parameter, symbols)
        parameters.append(parameter)
    result = trailing or prefix
    return ReflectedFunctionInfo(
        name=name, source_line=line + text.count("\n", 0, head.start(3)),
        is_virtual=bool("virtual" in modifiers or override or final), is_final=bool(final),
        return_type=value(result, False)[0], parameters=parameters, is_const=bool(const),
        return_const="const" in result.split())


def function_export(function: ReflectedFunctionInfo) -> dict:
    return {"Name": function.name, "Line": function.source_line, "Signature": function.signature,
            "Virtual": function.is_virtual, "Final": function.is_final}


def parse_functions(context, declaration, symbols=None, metadata_by_offset=None) -> list[ReflectedFunctionInfo]:
    symbol = declaration.symbol
    heads = dict(declaration.member_heads)
    functions = []
    for member in declaration.members:
        if member.token.group() != "DFUNCTION":
            continue
        line = context.scanner.line_number(member.token.start())
        location = f"{symbol.Header}: line {line}: DFUNCTION"
        if symbol.Kind != "class":
            raise ValueError(f"{location} is not supported on D{symbol.Kind.upper()}")
        if skip_trivia(context, member.boundary) != member.token.start():
            raise ValueError(f"{location} unsupported native method prefix")
        if member.end not in heads:
            raise ValueError(f"{location} requires a supported method")
        try:
            text = _head_text(context, member.end, heads[member.end])
            function = _method(text, symbol, symbols, context.scanner.line_number(member.end), marked=True)
        except ValueError as error:
            raise ValueError(f"{location} unsupported native {error}") from error
        if any(f.name == function.name for f in functions):
            raise ValueError(f"{location} duplicate DFUNCTION {function.name}: reflected overloads are unsupported")
        if metadata_by_offset is not None:
            metadata = metadata_by_offset.pop(member.token.start())
            function.call_in_editor = metadata.get("CallInEditor", False)
            function.script = {key: value for key, value in metadata.items() if key.startswith("Script")}
            function.category = metadata.get("Category", "Actions")
            function.display_name = metadata.get("DisplayName", "")
            function.tool_tip = metadata.get("ToolTip", "")
        functions.append(function)
    return functions


def _special_member(owner, text):
    head = _SPECIAL.match(text)
    if not head or head[2] != owner.short_name:
        return
    if head[1]:
        owner.has_destructor = True
        return
    close = CppSourceScanner(text).find_matching_parenthesis(head.end() - 1)
    arguments = text[head.end():close].strip()
    if arguments in ("", "void"):
        owner.has_default_constructor = True
    elif "FObjectInitializer" in arguments:
        parameters = CppSourceScanner(arguments).split_macro_arguments()
        if len(parameters) == 1 and _INITIALIZER.fullmatch(parameters[0].partition("=")[0]):
            owner.has_object_initializer_constructor = True


def collect_class_methods(context, declaration, owner, symbols, metadata_by_offset):
    # Direct header parses may have only local declarations. Resolve their chain
    # for slot lookup without changing the base spelling used by generated glue.
    base_name = owner.base_qualified_name
    if base_name:
        base_name = resolve_symbol_name(base_name, symbols, declaring_namespace=owner.namespace, kinds=("class",))
    declaration.symbol.BaseQualifiedName = base_name or ""
    inherited = visible_functions(symbols.get(base_name), symbols)
    owner.functions = parse_functions(context, declaration, symbols, metadata_by_offset)
    annotated = {f.name: f for f in owner.functions}
    marked = {m.end for m in declaration.members if m.token.group() == "DFUNCTION"}
    for start, end in declaration.member_heads:
        if owner.short_name in context.source[start:end]:
            _special_member(owner, _head_text(context, start, end))
        if not inherited and not annotated:
            continue
        text = _head_text(context, start, end)
        # Ignore calls in initializers, parameter lists and bodies.
        prefix = re.split(r"[=(\[]", text, maxsplit=1)[0]
        match = re.search(rf"\b({_NAME})\s*$", prefix)
        if not match or re.match(r"\s*using\s+[\w:]+::", prefix):
            continue
        name = match[1]
        if name not in inherited and name not in annotated:
            continue
        line = context.scanner.line_number(start + match.start(1))
        method = text[match.end(1):].lstrip().startswith("(")
        if name in annotated and not method:
            raise ValueError(f"{owner.header}:{line}: {name}: reflected overloads are unsupported")
        if name not in inherited:
            continue
        base, function = inherited[name]
        location = f"{owner.header}:{line}: {owner.qualified_name}::{name}"
        ancestor = f"{base.QualifiedName}::{name} at {base.Header}:{function['Line']}"
        if function["Final"]:
            raise ValueError(f"{location} cannot override final reflected ancestor {ancestor}")
        try:
            local = annotated[name] if start in marked else _method(text, declaration.symbol, symbols, line, marked=False)
        except ValueError:
            local = None
        if not local or not function["Virtual"] or local.signature != function["Signature"]:
            raise ValueError(f"{location} hides reflected ancestor {ancestor}; requires a compatible virtual override")
        if start in marked:
            raise repeated_function_error(owner.header, line, owner.qualified_name, base, function)
