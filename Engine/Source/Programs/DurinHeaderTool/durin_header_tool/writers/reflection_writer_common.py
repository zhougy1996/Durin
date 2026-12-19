from durin_header_tool.model.reflection_info import NamespaceSegment, ReflectedClassInfo

TAB = "\t"

def _cpp_string_literal(value: str) -> str:
    escaped = value.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\r", "\\r").replace("\t", "\\t")
    return f'"{escaped}"'


def _append_macro_line(builder: list[str], content: str, indent: int = 0, last: bool = False) -> None:
    builder.append((TAB * indent) + content + ("\n" if last else " \\\n"))


def _line(content: str = "", indent: int = 0) -> str:
    return f"{TAB * indent}{content}\n"


def _constructor_mode(class_info: ReflectedClassInfo) -> str:
    if class_info.has_default_constructor:
        return "default"
    return "object_initializer"


def _base_name_for_macro(class_info: ReflectedClassInfo) -> str:
    base = class_info.base_qualified_name or "Durin::DObject"
    # A global class has no namespace segment in the export key.
    return f"::{base}" if class_info.namespace and "::" not in base else base


def _bool_literal(value: bool) -> str:
    return "true" if value else "false"


def _append_lines_no_indent(builder: list[str], *lines: str) -> None:
    for content in lines:
        builder.append(f"{content}\n")


def _wrap_in_namespace(content: str, namespace_path: tuple[NamespaceSegment, ...]) -> str:
    if not namespace_path:
        return content
    builder: list[str] = []
    for depth, segment in enumerate(namespace_path):
        keyword = "inline namespace" if segment.is_inline else "namespace"
        depth_indent = TAB * depth
        builder.append(f"{depth_indent}{keyword} {segment.name}\n{depth_indent}{{\n")
    indent = TAB * len(namespace_path)
    for line in content.splitlines(keepends=True):
        builder.append(indent + line if line.strip() else line)
    for depth in range(len(namespace_path) - 1, -1, -1):
        builder.append(f"{TAB * depth}}}\n")
    return "".join(builder)
