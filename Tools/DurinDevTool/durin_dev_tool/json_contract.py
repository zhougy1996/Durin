"""Expose shared JSON contracts with DevTool diagnostics."""
from functools import wraps
from typing import Callable, ParamSpec, TypeVar

from durin_build import json_contract

from .errors import DevToolError


class JsonContractError(DevToolError):
    """A JSON document could not be decoded or did not match its schema."""


P = ParamSpec("P")
T = TypeVar("T")


def _adapt(operation: Callable[P, T]) -> Callable[P, T]:
    @wraps(operation)
    def call(*args: P.args, **kwargs: P.kwargs) -> T:
        try:
            return operation(*args, **kwargs)
        except (json_contract.JsonContractError, FileNotFoundError) as exc:
            raise JsonContractError(str(exc)) from exc

    return call


decode_json_contract = _adapt(json_contract.decode_json_contract)
parse_json_contract = _adapt(json_contract.parse_json_contract)
load_json_contract = _adapt(json_contract.load_json_contract)
