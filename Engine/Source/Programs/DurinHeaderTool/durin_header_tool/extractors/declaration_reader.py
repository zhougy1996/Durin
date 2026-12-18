"""Read the symbol projection of explicitly marked declarations."""
import re

from durin_header_tool import config
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.parser.declaration_reader import read_declarations
from durin_header_tool.parser.function_parser import function_export, parse_functions
from durin_header_tool.parser.preprocessor import active_source
from durin_header_tool.parser.source_context import HeaderSourceContext


EXPORT_GRAMMAR_VERSION = 5
_INTEGER = re.compile(r"u?int(?:8|16|32|64)")


def read_export_symbols(module: str, header: str) -> dict[str, ExportedSymbolInfo]:
    cfg = config.get_module_config(module)
    source = (cfg.module_dir / header).read_text(encoding="utf-8")
    try:
        context, _ = active_source(HeaderSourceContext(source), for_export=True)
    except ValueError as error:
        raise ValueError(f"{header}: {error}") from error
    symbols = {}
    for key, decl in read_declarations(context, cfg.api_macro, header).items():
        symbol = decl.symbol
        if symbol.Kind == "enum" and symbol.UnderlyingType not in ("int", "unsigned char"):
            if not (_INTEGER.fullmatch(symbol.UnderlyingType) and symbol.NamespacePath
                    and symbol.NamespacePath[0].name == "Durin"):
                line = context.scanner.line_number(decl.bounds[0])
                raise ValueError(f"{header}: line {line}: unsupported underlying type for enum {key}")
        symbol.Functions = [function_export(f) for f in parse_functions(context, decl)]
        symbols[key] = symbol
    return symbols
