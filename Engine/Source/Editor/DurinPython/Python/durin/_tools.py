"""Tool discovery and invocation through the current script job's endpoint."""

from _durin import _request

class _Tools:
    def __init__(self, owner):
        self._owner = owner

    def _check(self):
        _request("owner", (self._owner,))

    def list(self):
        self._check()
        return _request("list", ())

    def describe(self, toolset, tool):
        self._check()
        return _request("describe", (toolset, tool))

    def call(self, toolset, tool, arguments, *, version=None):
        self._check()
        return _request("call", (toolset, tool, arguments, version))
