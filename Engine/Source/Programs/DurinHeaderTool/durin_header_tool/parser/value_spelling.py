from functools import lru_cache
import re


def _normalize_type_spelling(type_spelling: str) -> str:
    return (
        type_spelling
        .replace("class ", "")
        .replace("struct ", "")
        .replace("enum ", "")
        .replace("const ", "")
        .replace(" &", "&")
        .replace(" *", "*")
        .strip()
    )


def _split_template_args(args: str) -> list[str]:
    result: list[str] = []
    depth = 0
    start = 0
    for index, char in enumerate(args):
        if char == "<":
            depth += 1
        elif char == ">":
            depth -= 1
        elif char == "," and depth == 0:
            result.append(args[start:index].strip())
            start = index + 1
    tail = args[start:].strip()
    if tail:
        result.append(tail)
    return result


_QUALIFIED_TYPE = re.compile(r"^(?:const|volatile)\b|\b(?:const|volatile)$|[*&]$")


@lru_cache(maxsize=512)
def _template_parts(spelling: str) -> tuple[str, tuple[str, ...]]:
    # Normalize only the template name. Children need their original qualifiers.
    head, opening, tail = spelling.strip().partition("<")
    if not opening:
        return "", ()
    name = _normalize_type_spelling(head).removeprefix("::")
    if name.startswith("Durin::T"):
        name = name.removeprefix("Durin::")
    return name, tuple(_split_template_args(tail[:-1])) if tail.endswith(">") else ()
