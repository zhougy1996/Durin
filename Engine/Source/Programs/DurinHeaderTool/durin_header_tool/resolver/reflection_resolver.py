import logging
from dataclasses import dataclass

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.model.export_info import ExportedSymbolInfo, load_module_export_file
from durin_header_tool.model.reflection_info import namespace_path_from_name


ExportedSymbols = dict[str, ExportedSymbolInfo]


@dataclass(frozen=True)
class SymbolResolution:
    spelling: str
    declaring_namespace: str
    kinds: tuple[str, ...]
    qualified_name: str = ""
    attempted_names: tuple[str, ...] = ()
    candidates: tuple[str, ...] = ()

    @property
    def resolved(self) -> bool:
        return bool(self.qualified_name)

    @property
    def ambiguous(self) -> bool:
        # A context-free spelling with several exported matches is genuinely
        # ambiguous. In a declaring namespace those unrelated matches are
        # diagnostic suggestions, not lexically viable candidates.
        return (
            not self.resolved
            and not self.declaring_namespace
            and len(self.candidates) > 1
        )


def _add_builtin_symbols(symbols: ExportedSymbols) -> None:
    for short_name in (
        "FVector2f", "FVector3f", "FVector4f",
        "FVector2", "FVector3", "FVector4",
        "FQuatf", "FQuat", "FMatrix4f", "FTransform", "FLinearColor",
    ):
        qualified_name = f"Durin::{short_name}"
        symbols.setdefault(qualified_name, ExportedSymbolInfo(
            Kind="struct", ShortName=short_name, Namespace="Durin", QualifiedName=qualified_name,
            NamespacePath=namespace_path_from_name("Durin"),
            Header="DObject/MathStructs.h", API="COREDOBJECT_API"
        ))
    for alias_name, canonical_name in (
        ("FVector2d", "FVector2"),
        ("FVector3d", "FVector3"),
        ("FVector4d", "FVector4"),
        ("FQuatd", "FQuat"),
    ):
        symbols.setdefault(f"Durin::{alias_name}", symbols[f"Durin::{canonical_name}"])


def _load_module_symbols(module_name: str) -> ExportedSymbols:
    path = utils.get_module_export_file_path(module_name)
    if not path.exists():
        raise FileNotFoundError(f"Export file for module '{module_name}' not found at expected path: {path}")
    return load_module_export_file(path).Symbols


def _load_symbols(module_name: str, *, include_self: bool) -> ExportedSymbols:
    exports = configs.collect_all_dependent_module_with_export_file(module_name)
    dependencies = [name for name in exports if name != module_name]
    logging.debug("[DHT] Export %s: loading exports from %d dependencies", module_name, len(dependencies))
    symbols: ExportedSymbols = {}
    for dependency in dependencies:
        symbols.update(_load_module_symbols(dependency))
    _add_builtin_symbols(symbols)
    if include_self and module_name in exports:
        symbols.update(_load_module_symbols(module_name))
    return symbols


def load_dependency_symbols(module_name: str) -> ExportedSymbols:
    return _load_symbols(module_name, include_self=False)


def load_available_symbols(module_name: str) -> ExportedSymbols:
    symbols = _load_symbols(module_name, include_self=True)
    logging.debug("[DHT] Reflection %s: loaded %d reflected symbols", module_name, len(symbols))
    return symbols


def resolve_symbol_name(
    short_or_qualified_name: str,
    symbols: ExportedSymbols,
    *,
    declaring_namespace: str = "",
    kinds: tuple[str, ...] = ("class", "enum", "struct"),
) -> str | None:
    resolution = resolve_symbol(
        short_or_qualified_name, symbols,
        declaring_namespace=declaring_namespace, kinds=kinds,
    )
    return resolution.qualified_name or None


def resolve_symbol(
    spelling: str,
    symbols: ExportedSymbols,
    *,
    declaring_namespace: str = "",
    kinds: tuple[str, ...] = ("class", "enum", "struct"),
) -> SymbolResolution:
    normalized = spelling.strip()
    globally_qualified = normalized.startswith("::")
    normalized = normalized[2:] if globally_qualified else normalized
    namespace_parts = [part for part in declaring_namespace.split("::") if part]

    if not normalized:
        attempted: tuple[str, ...] = ()
    elif globally_qualified:
        attempted = (normalized,)
    else:
        names: list[str] = []
        # An already fully qualified exported identity is authoritative.
        if "::" in normalized and normalized in symbols:
            names.append(normalized)
        for length in range(len(namespace_parts), -1, -1):
            candidate = "::".join((*namespace_parts[:length], normalized))
            if candidate not in names:
                names.append(candidate)
        attempted = tuple(names)

    for candidate_name in attempted:
        candidate = symbols.get(candidate_name)
        if candidate is not None and candidate.Kind in kinds:
            return SymbolResolution(
                spelling, declaring_namespace, kinds,
                qualified_name=candidate_name, attempted_names=attempted,
            )

    short_name = normalized.rsplit("::", 1)[-1]
    candidates = tuple(sorted(
        qualified_name for qualified_name, candidate in symbols.items()
        if candidate.Kind in kinds and candidate.ShortName == short_name
    ))
    return SymbolResolution(
        spelling, declaring_namespace, kinds,
        attempted_names=attempted, candidates=candidates,
    )


def symbol_resolution_diagnostic(resolution: SymbolResolution, header: str, subject: str) -> str:
    allowed = ", ".join(sorted(resolution.kinds))
    attempted = ", ".join(resolution.attempted_names) or "<none>"
    candidates = ", ".join(resolution.candidates) or "<none>"
    category = "ambiguous" if resolution.ambiguous else "unresolved"
    return (
        f"{header}: {subject} has {category} reflected type spelling '{resolution.spelling}' "
        f"from namespace '{resolution.declaring_namespace or '::'}' (allowed kinds: {allowed}); "
        f"lexical lookup: {attempted}; candidates: {candidates}"
    )
