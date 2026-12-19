"""The deliberately small native function signature contract."""

from durin_header_tool.model.export_info import ExportedSymbolInfo, repeated_function_error, visible_functions
from durin_header_tool.model.reflection_info import ReflectedFunctionInfo, ReflectedFunctionParameterInfo
from durin_header_tool.model.function_defaults import reflected_default
from durin_header_tool.parser.function_type import parse_function_type


def _bind_method(head, symbol, symbols, *, project=False):
    if not head.method:
        raise ValueError(head.error or "function")
    method = head.method

    def value(tokens, reference):
        if {"long", "class", "struct", "enum", "typename"} & set(tokens):
            raise ValueError("function type")
        result = parse_function_type(tokens, allow_reference=reference, symbols=symbols,
                                     namespace=symbol.Namespace, allow_unknown=project)
        if not result or (reference and result[0].kind == "Void"):
            raise ValueError("function type")
        return result

    parameters = []
    for argument in method.parameters:
        parameter = ReflectedFunctionParameterInfo(argument.name, *value(argument.tokens, True))
        if not project and argument.default:
            parameter.default_expression = argument.default
            parameter.default_value = reflected_default(parameter, symbols)
        parameters.append(parameter)
    return ReflectedFunctionInfo(
        name=method.name, source_line=method.line, is_virtual=method.virtual, is_final=method.final,
        return_type=value(method.result, False)[0], parameters=parameters,
        is_const=method.const, return_const=method.return_const)


def function_export(function: ReflectedFunctionInfo) -> dict:
    return {"Name": function.name, "Line": function.source_line, "Signature": function.signature,
            "Virtual": function.is_virtual, "Final": function.is_final}


def project_functions(declaration, symbol: ExportedSymbolInfo) -> list[dict]:
    return [function_export(f) for _, f in _read_functions(declaration, symbol, {}, project=True)]


def _read_functions(declaration, symbol, symbols, *, project=False):
    if not declaration.function_markers:
        return
    heads = {h.start: h for h in declaration.member_heads}
    names = set()
    for member in declaration.function_markers:
        line = member.line
        location = f"{symbol.Header}: line {line}: DFUNCTION"
        if member.invalid_prefix or (not project and member.local_prefix):
            raise ValueError(f"{location} unsupported native method prefix")
        if member.end not in heads:
            raise ValueError(f"{location} requires a supported method")
        try:
            function = _bind_method(heads[member.end], symbol, symbols, project=project)
        except ValueError as error:
            raise ValueError(f"{location} unsupported native {error}") from error
        if function.name in names:
            raise ValueError(f"{location} duplicate DFUNCTION {function.name}: reflected overloads are unsupported")
        names.add(function.name)
        yield member, function


def collect_class_methods(declaration, symbol, owner, symbols, metadata_by_offset):
    inherited = visible_functions(symbols.get(owner.base_qualified_name), symbols)
    for member, function in _read_functions(declaration, symbol, symbols):
        metadata = metadata_by_offset.pop(member.offset)
        function.call_in_editor = metadata.get("CallInEditor", False)
        function.script = {key: value for key, value in metadata.items() if key.startswith("Script")}
        function.category = metadata.get("Category", "Actions")
        function.display_name = metadata.get("DisplayName", "")
        function.tool_tip = metadata.get("ToolTip", "")
        owner.functions.append(function)
    annotated = {f.name: f for f in owner.functions}
    marked = {m.end for m in declaration.function_markers}
    for head in declaration.member_heads:
        if head.special == "destructor":
            owner.has_destructor = True
        elif head.special == "default":
            owner.has_default_constructor = True
        elif head.special == "initializer":
            owner.has_object_initializer_constructor = True
        name, line = head.name, head.line
        if name in annotated and not head.callable:
            raise ValueError(f"{owner.header}:{line}: {name}: reflected overloads are unsupported")
        if name not in inherited:
            continue
        base, function = inherited[name]
        location = f"{owner.header}:{line}: {owner.qualified_name}::{name}"
        ancestor = f"{base.QualifiedName}::{name} at {base.Header}:{function['Line']}"
        if function["Final"]:
            raise ValueError(f"{location} cannot override final reflected ancestor {ancestor}")
        try:
            local = annotated[name] if head.start in marked else _bind_method(head, symbol, symbols)
        except ValueError:
            local = None
        if not local or not function["Virtual"] or local.signature != function["Signature"]:
            raise ValueError(f"{location} hides reflected ancestor {ancestor}; requires a compatible virtual override")
        if head.start in marked:
            raise repeated_function_error(owner.header, line, owner.qualified_name, base, function)
