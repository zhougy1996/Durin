"""Function-specific constraints and the versioned export boundary."""
from dataclasses import dataclass
import re

from durin_header_tool.model.value_type import CPP_TYPES, FIELD_ONLY, MAX_DEPTH, WRAPPERS, ValueType


PASSING = {"Value": "", "ConstReference": " const&", "Reference": "&"}


def valid_function_type(value: ValueType, *, unresolved=False, depth=0):
    if value.kind in CPP_TYPES:
        return value.kind not in FIELD_ONLY
    if value.kind in ("Struct", "Enum", "Object", *WRAPPERS) or (unresolved and value.kind == "Named"):
        pattern = r"[A-Za-z_]\w*(?:::[A-Za-z_]\w*)*"
        return re.fullmatch(pattern, value.target.removeprefix("::") if unresolved else value.target) is not None
    if depth >= MAX_DEPTH:
        return False
    if value.kind == "Array":
        if value.arguments[0].kind in ("Void", "Bool"):
            return False
    elif value.kind == "Map":
        key, item = value.arguments
        if key.kind not in CPP_TYPES and key.kind != "Enum" and not (unresolved and key.kind == "Named"):
            return False
        if "Void" in (key.kind, item.kind):
            return False
    else:
        return False
    return all(valid_function_type(a, unresolved=unresolved, depth=depth + 1) for a in value.arguments)


def encode_type(value: ValueType):
    if value.kind == "Array":
        return {"Kind": "Array", "Inner": encode_type(value.arguments[0])}
    if value.kind == "Map":
        key, item = value.arguments
        return {"Kind": "Map", "Key": encode_type(key), "Value": encode_type(item)}
    return {"Kind": value.kind, "Name": value.target} if value.target else value.kind


def decode_type(data, depth=0) -> ValueType:
    if isinstance(data, str) and data in CPP_TYPES:
        return ValueType(data)
    if isinstance(data, dict):
        kind = data.get("Kind")
        if set(data) == {"Kind", "Name"} and kind in ("Named", "Enum", "Struct", "Object", *WRAPPERS):
            if isinstance(data["Name"], str):
                return ValueType(kind, data["Name"])
        if depth < MAX_DEPTH and kind in ("Array", "Map"):
            keys = ("Inner",) if kind == "Array" else ("Key", "Value")
            if set(data) == {"Kind", *keys}:
                return ValueType(kind, arguments=tuple(decode_type(data[key], depth + 1) for key in keys))
    raise ValueError("Invalid exported function type")


@dataclass(frozen=True)
class FunctionSignature:
    is_const: bool
    result: ValueType
    parameters: tuple[tuple[ValueType, str], ...] = ()

    @classmethod
    def from_parts(cls, result, parameters, is_const):
        return cls(is_const, result, tuple((p.value_type, p.passing) for p in parameters))

    def resolve(self, symbols, namespace):
        def resolve(value):
            return value.resolve(symbols, namespace, "DFUNCTION", "function value type")

        return FunctionSignature(self.is_const, resolve(self.result),
                                 tuple((resolve(t), passing) for t, passing in self.parameters))

    def valid(self, unresolved=False):
        return valid_function_type(self.result, unresolved=unresolved) and all(
            t.kind != "Void" and valid_function_type(t, unresolved=unresolved) and passing in PASSING
            for t, passing in self.parameters)

    def to_json(self):
        return {"Const": self.is_const, "Return": encode_type(self.result),
                "Parameters": [{"Type": encode_type(t), "Passing": passing} for t, passing in self.parameters]}

    @classmethod
    def from_json(cls, data, *, unresolved=False):
        if (not isinstance(data, dict) or set(data) != {"Const", "Return", "Parameters"}
                or type(data["Const"]) is not bool or not isinstance(data["Parameters"], list)):
            raise ValueError("Invalid exported function signature")
        parameters = []
        for p in data["Parameters"]:
            if not isinstance(p, dict) or set(p) != {"Type", "Passing"} or not isinstance(p["Passing"], str):
                raise ValueError("Invalid exported function parameter")
            parameters.append((decode_type(p["Type"]), p["Passing"]))
        signature = cls(data["Const"], decode_type(data["Return"]), tuple(parameters))
        if not signature.valid(unresolved):
            raise ValueError("Invalid exported function signature")
        return signature


def synthetic_function_declaration(function: dict) -> str:
    signature = function["Signature"]
    arguments = [f"{t.cpp(parser=True)}{PASSING[passing]} p{index}"
                 for index, (t, passing) in enumerate(signature.parameters)]
    return (("virtual " if function["Virtual"] else "") + signature.result.cpp(parser=True)
            + f" {function['Name']}({', '.join(arguments)})"
            + (" const" if signature.is_const else "") + (" final" if function["Final"] else "") + ";")
