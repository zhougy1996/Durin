import re
from unittest import mock

import pytest

from durin_header_tool import config as configs
from durin_header_tool.model.value_type import ValueType
from durin_header_tool.resolver.reflection_resolver import load_available_symbols
from reflection_test_support import exported_symbol, parse_header


def parse_fields(tmp_path, fields, symbols=None):
    if symbols is None:
        symbols = {
            "Durin::DObject": exported_symbol("Durin::DObject"),
            "Fixture::FTrivialOps": exported_symbol("Fixture::FTrivialOps", "struct"),
        }
    source = "DSTRUCT() struct FOwner {\n    GENERATED_BODY()\n" + fields + "\n};\n"
    return parse_header(tmp_path, source, symbols).structs[0].properties


def test_metadata_keeps_quoted_delimiters_and_extension_order(tmp_path):
    prop, = parse_fields(
        tmp_path,
        'DPROPERTY(ToolTip="x=1, y=2", Category="A=B", ScriptName="Alias", '
        'LegacyNames="Old;Older", MetaData="Hint=a=b;Visible") float Value;'
    )
    assert prop.typed_metadata.tooltip == "x=1, y=2"
    assert prop.typed_metadata.category == "A=B"
    assert prop.legacy_names == ["Old", "Older"]
    assert prop.metadata == [("Hint", "a=b"), ("Visible", "true"), ("ScriptName", "Alias")]


@pytest.mark.parametrize("spelling", ["uint32", "::uint32"])
def test_fixed_width_integer_spellings_use_global_canonical_type(tmp_path, spelling):
    prop, = parse_fields(tmp_path, f"DPROPERTY() {spelling} Value;")

    assert prop.kind == "UInt32"
    assert prop.value_type.cpp(field=True) == "::uint32"


@pytest.mark.parametrize(("fields", "diagnostic"), [
    ('DPROPERTY(LegacyNames="Current") float Current;', "LegacyNames must not contain the current property name"),
    ('DPROPERTY(LegacyNames="Second") float First; DPROPERTY() float Second;', "collides with a current property name"),
    ('DPROPERTY(LegacyNames="Old") float First; DPROPERTY(LegacyNames="Old") float Second;', "share legacy name 'Old'"),
])
def test_property_legacy_name_collisions_are_rejected(tmp_path, fields, diagnostic):
    with pytest.raises(ValueError, match=re.escape(diagnostic)):
        parse_fields(tmp_path, fields)


@pytest.mark.parametrize("name,kind", [("FData", "Struct"), ("EMode", "Enum")])
def test_ambiguous_properties_require_a_visible_namespace(tmp_path, name, kind):
    symbols = {
        f"{ns}::{name}": exported_symbol(f"{ns}::{name}", kind.lower())
        for ns in ("Beta", "Alpha")
    }
    with pytest.raises(ValueError, match=name):
        parse_fields(tmp_path, f"DPROPERTY() {name} Value;", symbols)
    source = ("namespace Alpha { DSTRUCT() struct FOwner { GENERATED_BODY() "
              f"DPROPERTY() {name} Local; DPROPERTY() Alpha::{name} Explicit; " + "}; }")
    info = parse_header(tmp_path, source, symbols)
    local, explicit = info.structs[0].properties
    assert local.value_type == explicit.value_type == ValueType(kind, f"Alpha::{name}")


def test_typed_property_metadata(tmp_path):
    prop, = parse_fields(tmp_path, """
        DPROPERTY(Edit, ReadOnly, DisplayName="Scalar Value", ToolTip="Authored scalar", Category="Numbers",
                  Units="Percent", Step="1", Precision=3, ClampMin="-100", ClampMax="100", UIMin="-50", UIMax="50")
        float Value;
    """)
    assert prop.has_flag("Edit") and prop.has_flag("ReadOnly")
    metadata = prop.typed_metadata
    assert metadata is not None
    assert (metadata.display_name, metadata.tooltip, metadata.category) == (
        "Scalar Value", "Authored scalar", "Numbers"
    )
    assert (metadata.units, metadata.numeric_kind, metadata.precision) == ("Percent", "Float", 3)
    assert (metadata.step, metadata.clamp_min, metadata.clamp_max, metadata.ui_min, metadata.ui_max) == (
        "1", "-100", "100", "-50", "50"
    )


@pytest.mark.parametrize(
    ("annotation", "diagnostic"),
    [
        ('Step = "1"', "numeric metadata requires the Edit property flag"),
        ('EditorOnly, Step = "1"', "numeric metadata requires the Edit property flag"),
        ('Edit, Step = "nan"', "Step must be finite"),
        ('Edit, Step = "0"', "Step must be positive"),
        ('Edit, ClampMin = "2", ClampMax = "1"', "ClampMin exceeds ClampMax"),
        ('Edit, Units = "Pixels"', "unknown Units value 'Pixels'"),
        ('Edit, Precision = 10', "Precision exceeds the Float limit of 9"),
        ('Edit, Step = "1e-1000"', "Step is outside the float range"),
        ('Edit, DisplayName = "A", DisplayName = "B"', "duplicate metadata key 'DisplayName'"),
        ('Edit, DisplayName = "A", MetaData = "DisplayName=B"', "cannot also be declared through MetaData"),
        ("Editoronly", "unknown property specifier 'Editoronly'"),
        ("EditorOnly, EditorOnly", "duplicate property specifier 'EditorOnly'"),
    ],
)
def test_invalid_property_annotations_have_stable_diagnostics(tmp_path, annotation, diagnostic):
    with pytest.raises(ValueError, match=re.escape(diagnostic)):
        parse_fields(tmp_path, f"DPROPERTY({annotation}) float Value;")


def test_integer_metadata_preserves_uint64_range_and_canonicalizes_leading_zeroes(tmp_path):
    prop, = parse_fields(
        tmp_path,
        'DPROPERTY(Edit, ClampMin="0", ClampMax="18446744073709551615", Step="0008") uint64 Value;'
    )
    assert prop.typed_metadata.clamp_max == "18446744073709551615"
    assert prop.typed_metadata.step == "8"


def test_nontransactional_and_transient_flags_are_independent(tmp_path):
    first, both = parse_fields(
        tmp_path,
        "DPROPERTY(NonTransactional) int32 First; DPROPERTY(Transient, NonTransactional) int32 Both;"
    )
    assert first.has_flag("NonTransactional") and not first.has_flag("Transient")
    assert both.has_flag("NonTransactional") and both.has_flag("Transient")


@pytest.mark.parametrize(
    "specifiers",
    [("Deprecated", "EditorOnly"), ("EditorOnly", "Deprecated")],
)
def test_deprecated_editor_only_property_is_accepted(tmp_path, specifiers):
    prop, = parse_fields(tmp_path, f"DPROPERTY({', '.join(specifiers)}) int32 Value_DEPRECATED;")
    assert all(prop.has_flag(flag) for flag in specifiers)
    assert prop.deprecation is not None
    assert prop.deprecation.historical_name == "Value"


@pytest.mark.parametrize(
    ("name", "annotation", "diagnostic"),
    [
        ("Old", "Deprecated", "must end in _DEPRECATED"),
        ("Old_DEPRECATED", 'Deprecated, MigratesTo = "Value"', "does not accept migration metadata"),
        ("Old_DEPRECATED", "Deprecated, Edit", "cannot be combined with Edit or Transient"),
    ],
)
def test_invalid_deprecated_routes_have_stable_diagnostics(tmp_path, name, annotation, diagnostic):
    with pytest.raises(ValueError, match=re.escape(diagnostic)):
        parse_fields(tmp_path, f"DPROPERTY({annotation}) int32 {name};")


@pytest.mark.parametrize("spelling", [
    "std::vector<std::byte>", "std::vector<std::vector<std::byte>>", "std::vector<FByteBuffer>",
])
def test_unsupported_blob_containers_are_rejected(tmp_path, spelling):
    with pytest.raises(ValueError, match=re.escape(f"unsupported non-hermetic type spelling '{spelling}'")):
        parse_fields(tmp_path, f"DPROPERTY() {spelling} Value;")


def test_byte_blob_and_nested_container_types(tmp_path):
    properties = parse_fields(
        tmp_path,
        "DPROPERTY() std::byte Byte; DPROPERTY() FByteBuffer Blob; "
        "DPROPERTY() Durin::FByteBuffer Qualified; DPROPERTY() Durin::FEditorBulkData Payload; "
        "DPROPERTY() std::vector<std::vector<std::vector<std::vector<int32>>>> Nested;"
    )
    assert [prop.kind for prop in properties] == ["Byte", "Blob", "Blob", "BulkData", "Array"]


@pytest.mark.parametrize("kind", ["Soft", "Weak"])
def test_object_wrapper_storage_and_nested_targets(tmp_path, kind):
    wrapper = f"Durin::T{kind}ObjectPtr<Durin::DObject>"
    direct, fixed, array, mapping = parse_fields(tmp_path, f"""
        DPROPERTY(Transient) {wrapper} Direct;
        DPROPERTY(Edit) {wrapper} Fixed[2];
        DPROPERTY() std::vector<{wrapper}> Values;
        DPROPERTY() std::unordered_map<std::string, std::vector<{wrapper}>> Lookup;
    """)
    assert direct.kind == f"{kind}Object"
    assert direct.referenced_type == "Durin::DObject"
    assert direct.has_flag("Transient")
    assert fixed.array_dim == 2 and fixed.has_flag("Edit")
    assert array.value_type.arguments[0] == direct.value_type
    assert mapping.value_type.arguments[1].arguments[0] == direct.value_type
    assert not any(prop.has_flag("Transient") for prop in (fixed, array, mapping))


@pytest.mark.parametrize("kind", ["Soft", "Weak"])
@pytest.mark.parametrize("spelling, code", [
    ("Durin::F{}ObjectPtr", "001"),
    ("Durin::T{}ObjectPtr", "001"),
    ("const Durin::T{}ObjectPtr<Durin::DObject>", "003"),
    ("Durin::T{}ObjectPtr<Durin::DObject&>", "003"),
    ("Durin::T{}ObjectPtr<Fixture::FTrivialOps>", "004"),
    ("Durin::T{}ObjectPtr<Fixture::DMissing>", "005"),
    ("std::unordered_map<Durin::T{}ObjectPtr<Durin::DObject>, float>", "006"),
])
def test_invalid_object_wrappers(tmp_path, kind, spelling, code):
    with pytest.raises(ValueError, match=rf"DHT-{kind.upper()}{code}.*Value"):
        parse_fields(tmp_path, f"DPROPERTY() {spelling.format(kind)} Value;")


@pytest.mark.parametrize(
    ("declaration", "kind"),
    [
        ("FSoftAlias Value;", "Soft"),
        ("std::vector<FSoftAlias> Value;", "Soft"),
        ("FWeakAlias Value;", "Weak"),
        ("std::unordered_map<FSoftAlias, FWeakAlias> Value;", "Soft"),
        ("std::unordered_map<Durin::FSoftObjectPtr, FWeakAlias> Value;", "Weak"),
    ],
)
def test_wrapper_alias_diagnostics_precede_spelling_checks(tmp_path, declaration, kind):
    source = (
        "namespace Fixture {\n"
        "using FSoftAlias = Durin::TSoftObjectPtr<Durin::DObject>;\n"
        "using FWeakAlias = Durin::TWeakObjectPtr<Durin::DObject>;\n"
        "DSTRUCT() struct FOwner { GENERATED_BODY()\n"
        f"DPROPERTY() {declaration}\n" + "}; }"
    )
    with pytest.raises(ValueError, match=rf"DHT-{kind.upper()}002.*Value"):
        parse_header(tmp_path, source, {})



@pytest.mark.parametrize("spelling, code", [
    ("std::vector<bool>", "002"),
    ("std::vector<int32, FAllocator>", "001"),
    ("std::unordered_map<int32, float, FHash>", "003"),
    ("std::unordered_map<Durin::DObject*, float>", "004"),
    ("std::vector<std::vector<std::vector<std::vector<std::vector<float>>>>>", "005"),
])
def test_invalid_container_types(tmp_path, spelling, code):
    with pytest.raises(ValueError, match=rf"DHT-CONT{code}.*Value"):
        parse_fields(tmp_path, f"DPROPERTY() {spelling} Value;")


def test_default_vector_intrinsics_are_available(tmp_path):
    with mock.patch.object(configs, "collect_all_dependent_module_with_export_file", return_value=[]):
        symbols = load_available_symbols("Fixture")
    for source_type in ("FVector2d", "FVector3d", "FVector4d", "FQuatd", "FQuatf", "FMatrix4f"):
        qualified = f"Durin::{source_type}"
        direct, array, mapping = parse_fields(
            tmp_path,
            f"DPROPERTY() {qualified} Direct[3]; "
            f"DPROPERTY() std::vector<{qualified}> Values; "
            f"DPROPERTY() std::unordered_map<std::string, {qualified}> Named;", symbols,
        )
        assert direct.kind == "Struct" and direct.array_dim == 3
        assert array.kind == "Array" and array.value_type.arguments[0] == direct.value_type
        assert mapping.kind == "Map" and mapping.value_type.arguments[1] == direct.value_type
