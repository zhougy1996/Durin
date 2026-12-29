"""Direct target edges in one configuration and visibility scope."""
from collections.abc import Iterable


class MissingDependency(ValueError):
    def __init__(self, owner: str, child: str):
        super().__init__(f"{owner} links missing target {child}")
        self.owner = owner


class TargetGraph:
    def __init__(self) -> None:
        self._edges: dict[str, frozenset[str]] = {}
        self._closures: dict[str, frozenset[str]] = {}

    def update(self, changes: dict[str, frozenset[str]]) -> None:
        """Apply a complete delta. A changed child can affect any previously queried root."""
        for name, links in changes.items():
            for child in sorted(links):
                if child not in changes and child not in self._edges:
                    raise MissingDependency(name, child)
        if self._edges.keys() & changes.keys():
            self._closures.clear()
        self._edges.update(changes)

    def closure(self, roots: Iterable[str]) -> frozenset[str]:
        reached = set()
        for root in roots:
            if root not in self._edges:
                raise ValueError(f"Missing target {root}")
            # Roots share direct inputs. Cache those subgraphs only
            # after exhausting the worklist, including every exit from cycles.
            reached.add(root)
            for child in self._edges[root]:
                if child not in reached:
                    reached.update(self._reachable(child))
        return frozenset(reached)

    def _reachable(self, start: str) -> frozenset[str]:
        if start not in self._closures:
            seen = set()
            pending = [start]
            while pending:
                name = pending.pop()
                if name in seen:
                    continue
                if name in self._closures:
                    seen.update(self._closures[name])
                else:
                    seen.add(name)
                    pending.extend(self._edges[name])
            self._closures[start] = frozenset(seen)
        return self._closures[start]
