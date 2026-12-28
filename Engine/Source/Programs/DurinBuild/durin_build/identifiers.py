"""Identifier rules shared by project and plugin descriptors."""
import re
from typing import TypeGuard


_IDENTIFIER = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")


def is_identifier(value: object) -> TypeGuard[str]:
    return isinstance(value, str) and _IDENTIFIER.fullmatch(value) is not None


def is_identifier_list(value: object) -> TypeGuard[list[str]]:
    return (
        isinstance(value, list)
        and all(is_identifier(name) for name in value)
        and len({name.casefold() for name in value}) == len(value)
    )
