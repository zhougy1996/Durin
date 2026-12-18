"""Function value types shared by declaration extraction and Clang parsing."""
import re

from durin_header_tool.model.function_signature import valid_function_type
from durin_header_tool.model.value_type import CONTAINERS, WRAPPERS, VALUE_KINDS, MAX_DEPTH, ValueType
from durin_header_tool.parser.value_spelling import _template_parts


_FUNCTION_KINDS = {**VALUE_KINDS, "int": "Int32", "signed int": "Int32", "unsigned int": "UInt32",
                   "short": "Int16", "unsigned short": "UInt16", "signed char": "Int8", "unsigned char": "UInt8"}
_WRAPPER_KINDS = {name: kind for kind, name in WRAPPERS.items()}


def parse_function_type(tokens: list[str], *, allow_reference: bool, symbols=None, namespace="", allow_unknown=False):
    if not tokens or any(token in tokens for token in ("&&", "[", "]", "=", "volatile")):
        return None
    passing = "Value"
    if "&" in tokens:
        if not allow_reference or tokens[-1] != "&" or tokens.count("&") != 1:
            return None
        passing = "ConstReference" if "const" in tokens else "Reference"
        tokens = tokens[:-1]
    # Only top-level const is a passing qualifier. Const pointees and nested const
    # values are different types and cannot be erased from the reflected schema.
    if tokens and tokens[-1] == "const":
        tokens = tokens[:-1]
    if tokens and tokens[0] == "const":
        if tokens[-1] == "*":
            return None
        tokens = tokens[1:]
    if "const" in tokens:
        return None
    spelling = " ".join(tokens).replace(" :: ", "::").replace(":: ", "::")
    value = _parse_value_spelling(spelling, allow_unknown=allow_unknown or bool(symbols))
    if not value or not valid_function_type(value, unresolved=True):
        return None
    if symbols is not None and not allow_unknown:
        try:
            value = value.resolve(symbols, namespace, "DFUNCTION", "function value type")
        except ValueError:
            return None
        if not valid_function_type(value):
            return None
    return value, passing


def _parse_value_spelling(spelling, *, allow_unknown, depth=0):
    spelling = re.sub(r"\s*([<>,*])\s*", r"\1", spelling).strip()
    # The general template splitter discards a trailing empty argument.
    if ",>" in spelling:
        return None
    primitive = _FUNCTION_KINDS.get(spelling.removeprefix("::").removeprefix("Durin::"))
    if primitive:
        return ValueType(primitive)
    name, args = _template_parts(spelling)
    if name in CONTAINERS:
        kind = CONTAINERS[name]
        if depth >= MAX_DEPTH or len(args) != (1 if kind == "Array" else 2):
            return None
        children = tuple(_parse_value_spelling(a, allow_unknown=allow_unknown, depth=depth + 1) for a in args)
        return ValueType(kind, arguments=children) if all(children) else None
    if allow_unknown:
        if name in _WRAPPER_KINDS:
            return ValueType(_WRAPPER_KINDS[name], args[0]) if len(args) == 1 else None
        return ValueType("Object" if spelling.endswith("*") else "Named", spelling.removesuffix("*").strip())
    return None
