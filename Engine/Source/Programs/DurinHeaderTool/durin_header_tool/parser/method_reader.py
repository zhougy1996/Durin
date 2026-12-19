"""Capture method syntax before ancestor names or exported types are known."""
import re

from durin_header_tool.model.source import MemberHead, Method, Parameter
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner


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


def _method(text, owner, api, line, marked):
    head = _METHOD.match(text)
    if not head:
        raise ValueError("function")
    if head[3] == owner:
        raise ValueError("DFUNCTION requires a supported method")
    modifiers, prefix, name = head.groups()
    modifiers = modifiers.split()
    if any(m.endswith("_API") and m != api for m in modifiers):
        raise ValueError("method prefix")
    close = CppSourceScanner(text).find_matching_parenthesis(head.end() - 1)
    tail = _SUFFIX.fullmatch(text, close + 1) if close else None
    if not tail or bool(tail[2]) != (prefix == "auto") or (marked and tail[5]):
        raise ValueError("function")
    const, trailing, override, final, _ = tail.groups()

    def tokens(spelling):
        return tuple(re.findall(r"::|\w+|\S", spelling))

    parameters = []
    for argument in CppSourceScanner(text[head.end():close]).split_function_parameters():
        declaration, equals, default = argument.partition("=")
        param = _PARAMETER.fullmatch(declaration)
        if param and (param[1].strip() == "const" or param[2] in ("const", "int", "short", "char")):
            param = None
        if (not param and marked) or (equals and not default.strip()):
            raise ValueError("parameter")
        spelling, identifier = param.groups() if param else (declaration, "")
        expression = " ".join(_DEFAULT_TOKEN.findall(default)) if marked and equals else ""
        parameters.append(Parameter(identifier, tokens(spelling), expression))
    result = trailing or prefix
    return Method(name, line + text.count("\n", 0, head.start(3)), tokens(result), tuple(parameters),
                  bool("virtual" in modifiers or override or final), bool(final), bool(const),
                  "const" in result.split())


def _special_member(owner, text):
    head = _SPECIAL.match(text)
    if not head or head[2] != owner:
        return
    if head[1]:
        return "destructor"
    close = CppSourceScanner(text).find_matching_parenthesis(head.end() - 1)
    arguments = text[head.end():close].strip()
    if arguments in ("", "void"):
        return "default"
    elif "FObjectInitializer" in arguments:
        parameters = CppSourceScanner(arguments).split_macro_arguments()
        if len(parameters) == 1 and _INITIALIZER.fullmatch(parameters[0].partition("=")[0]):
            return "initializer"


def read_head(context, owner, api, start, end, marked):
    text = _head_text(context, start, end)
    special = _special_member(owner, text) or ""
    # Ignore calls in initializers, parameter lists and bodies.
    prefix = re.split(r"[=(\[]", text, maxsplit=1)[0]
    match = re.search(rf"\b({_NAME})\s*$", prefix)
    if re.match(r"\s*using\s+[\w:]+::", prefix):
        match = None
    name = match[1] if match else ""
    callable_head = bool(match and text[match.end(1):].lstrip().startswith("("))
    if not (marked or name or special):
        return None
    line = context.scanner.line_number(start + (match.start(1) if match else 0))
    method = None
    error = ""
    if marked or callable_head:
        try:
            method = _method(text, owner, api, context.scanner.line_number(start), marked)
        except ValueError as exc:
            error = str(exc)
    return MemberHead(start, name, line, callable_head, special, method, error)
