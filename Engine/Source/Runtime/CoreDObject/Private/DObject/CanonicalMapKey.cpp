#include "DObject/CanonicalMapKey.h"
#include "DObject/PackageContainer.h"
#include "PackageFormatInternal.h"
#include "Misc/StringHelper.h"

namespace Durin::ObjectPackage
{
	namespace
	{
		template<std::unsigned_integral T>
		auto AppendBigEndian(FByteBuffer& Out, T Value) -> void
		{
			for (size_t Index = sizeof(T); Index > 0; --Index)
				Out.push_back(static_cast<std::byte>(Value >> ((Index - 1) * 8)));
		}

		template<std::integral T>
		auto AppendSortableInteger(FByteBuffer& Out, T Value) -> void
		{
			using U = std::make_unsigned_t<T>;
			U Bits = std::bit_cast<U>(Value);
			if constexpr (std::is_signed_v<T>) Bits ^= U(1) << (sizeof(U) * 8 - 1);
			AppendBigEndian(Out, Bits);
		}

		template<std::unsigned_integral T>
		auto AppendSortableFloatBits(FByteBuffer& Out, T Bits) -> void
		{
			constexpr T Sign = T(1) << (sizeof(T) * 8 - 1);
			if ((Bits & ~Sign) == 0) Bits = 0;
			Bits = (Bits & Sign) ? ~Bits : (Bits ^ Sign);
			AppendBigEndian(Out, Bits);
		}

		auto Fail(ECanonicalMapKeyError Code, FPropertyTypeName Type,
			const FSerializedValue& Value, size_t ActualCount = 0, size_t ExpectedCount = 0)
			-> std::expected<void, FCanonicalMapKeyError>
		{
			return std::unexpected(FCanonicalMapKeyError{Code, Type.GetKind(), Type.GetNumericParameter(), Value.Signed, Value.Unsigned, ActualCount, ExpectedCount});
		}

		auto At(std::expected<void, FCanonicalMapKeyError> Result, size_t Index) -> std::expected<void, FCanonicalMapKeyError>
		{
			Result.error().ValueRoute.insert(Result.error().ValueRoute.begin(), Index);
			return Result;
		}

		auto CanonicalKind(EPropertyTypeKind Kind) -> std::optional<ECanonicalMapKeyKind>
		{
			switch (Kind)
			{
			case EPropertyTypeKind::Bool: return ECanonicalMapKeyKind::Bool;
			case EPropertyTypeKind::I8: return ECanonicalMapKeyKind::I8;
			case EPropertyTypeKind::I16: return ECanonicalMapKeyKind::I16;
			case EPropertyTypeKind::I32: return ECanonicalMapKeyKind::I32;
			case EPropertyTypeKind::I64: return ECanonicalMapKeyKind::I64;
			case EPropertyTypeKind::U8: return ECanonicalMapKeyKind::U8;
			case EPropertyTypeKind::U16: return ECanonicalMapKeyKind::U16;
			case EPropertyTypeKind::U32: return ECanonicalMapKeyKind::U32;
			case EPropertyTypeKind::U64: return ECanonicalMapKeyKind::U64;
			case EPropertyTypeKind::F32: return ECanonicalMapKeyKind::F32;
			case EPropertyTypeKind::F64: return ECanonicalMapKeyKind::F64;
			case EPropertyTypeKind::String: return ECanonicalMapKeyKind::String;
			case EPropertyTypeKind::Name: return ECanonicalMapKeyKind::Name;
			case EPropertyTypeKind::Guid: return ECanonicalMapKeyKind::Guid;
			case EPropertyTypeKind::Enum: return ECanonicalMapKeyKind::Enum;
			case EPropertyTypeKind::Intrinsic: case EPropertyTypeKind::Struct: return ECanonicalMapKeyKind::Struct;
			case EPropertyTypeKind::Byte: return ECanonicalMapKeyKind::Byte;
			default: return std::nullopt;
			}
		}

		auto AppendIntrinsic(FPropertyTypeName Type, const FSerializedValue& Value,
			FCanonicalMapKeyWriter& Writer) -> std::expected<void, FCanonicalMapKeyError>
		{
			Writer.WriteType(ECanonicalMapKeyKind::Struct);
			const auto Code = Type.GetNumericParameter();
			if (Code == 5)
			{
				if (Value.ComponentBits.size() != 10)
					return Fail(ECanonicalMapKeyError::TransformComponentCount, Type, Value, Value.ComponentBits.size(), 10);
				for (const auto [Ordinal, Layout, Offset, Count] : {
					std::tuple<uint32, uint64, size_t, size_t>{0, 4, 0, 4},
					std::tuple<uint32, uint64, size_t, size_t>{1, 2, 4, 3},
					std::tuple<uint32, uint64, size_t, size_t>{2, 2, 7, 3}})
				{
					Writer.WriteStructField(Ordinal, 0);
					const auto Child = FPropertyTypeName::TryIntern(EPropertyTypeKind::Intrinsic, {}, Layout);
					FSerializedValue ChildValue;
					ChildValue.ComponentBits.assign(
						Value.ComponentBits.begin() + static_cast<ptrdiff_t>(Offset),
						Value.ComponentBits.begin() + static_cast<ptrdiff_t>(Offset + Count));
					if (auto Result = AppendIntrinsic(Child, ChildValue, Writer); !Result) return At(std::move(Result), Ordinal);
				}
				return {};
			}

			const uint64 Count = Code == 1 ? 2 :
				(Code == 2 ? 3 : (Code == 3 || Code == 4 || Code == 6 ? 4 : 0));
			if (Count == 0 || Value.ComponentBits.size() != Count)
				return Fail(ECanonicalMapKeyError::IntrinsicLayout, Type, Value, Value.ComponentBits.size(), Count);
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				Writer.WriteStructField(Index, 0);
				if (Code == 6)
				{
					Writer.WriteType(ECanonicalMapKeyKind::F32);
					Writer.WriteFloat32Bits(static_cast<uint32>(Value.ComponentBits[Index]));
				}
				else
				{
					Writer.WriteType(ECanonicalMapKeyKind::F64);
					Writer.WriteFloat64Bits(Value.ComponentBits[Index]);
				}
			}
			return {};
		}

		auto AppendStruct(FPropertyTypeName Type, const FSerializedValue& Value,
			FCanonicalMapKeyWriter& Writer) -> std::expected<void, FCanonicalMapKeyError>
		{
			if (Value.Baseline != EArchiveStructBaseline::Complete || !Value.Elements.empty())
				return Fail(ECanonicalMapKeyError::StructFieldCount, Type, Value);
			Writer.WriteType(ECanonicalMapKeyKind::Struct);
			// Tagged keys must use the same ordinals before and after canonical field ordering.
			const auto Sorted = Private::SortedProperties(Value.Properties);
			for (size_t Ordinal = 0; Ordinal < Value.Properties.size(); ++Ordinal)
			{
				const auto& Tag = *Sorted[Ordinal];
				const auto Child = Tag.Type;
				const auto& ChildValue = Tag.Value;
				if (Child.IsEmpty()) return At(Fail(ECanonicalMapKeyError::UnsupportedType, Type, Value), Ordinal);
				if (Child.GetKind() == EPropertyTypeKind::FixedArray)
				{
					const FContainerLayout Layout(Child);
					const auto Count = Layout.Count(ChildValue);
					if (!Count || Child.GetNumericParameter() != *Count)
						return At(Fail(ECanonicalMapKeyError::FixedArrayShape, Child, ChildValue, Count.value_or(0), Child.GetNumericParameter()), Ordinal);
					FSerializedValue Scalar;
					for (size_t Index = 0; Index < *Count; ++Index)
					{
						Writer.WriteStructField(static_cast<uint32>(Ordinal), static_cast<uint32>(Index));
						if (auto Result = Private::AppendCanonicalMapKey(Child.GetParameter(0), Layout.At(ChildValue, Index, 0, Scalar), Writer); !Result)
							return At(At(std::move(Result), Index), Ordinal);
					}
				}
				else
				{
					Writer.WriteStructField(static_cast<uint32>(Ordinal), 0);
					if (auto Result = Private::AppendCanonicalMapKey(Child, ChildValue, Writer); !Result) return At(std::move(Result), Ordinal);
				}
			}
			return {};
		}
	}

	auto Private::AppendCanonicalMapKey(FPropertyTypeName Type, const FSerializedValue& Value,
		FCanonicalMapKeyWriter& Writer) -> std::expected<void, FCanonicalMapKeyError>
	{
		if (Type.GetKind() == EPropertyTypeKind::Intrinsic) return AppendIntrinsic(Type, Value, Writer);
		if (Type.GetKind() == EPropertyTypeKind::Struct) return AppendStruct(Type, Value, Writer);
		const auto Tag = CanonicalKind(Type.GetKind());
		if (!Tag) return Fail(ECanonicalMapKeyError::UnsupportedType, Type, Value);
		Writer.WriteType(*Tag);
		const auto Storage = Type.GetStorageKind();
		switch (Storage)
		{
		case EPropertyTypeKind::Bool: Writer.WriteBool(Value.Bool); return {};
		case EPropertyTypeKind::I8: case EPropertyTypeKind::I16: case EPropertyTypeKind::I32: case EPropertyTypeKind::I64:
			if (!Private::SignedFits(Storage, Value.Signed))
				return Fail(Type.GetKind() == EPropertyTypeKind::Enum ? ECanonicalMapKeyError::EnumOutOfRange
					: ECanonicalMapKeyError::SignedOutOfRange, Type, Value);
			Writer.WriteSigned(Value.Signed, static_cast<ECanonicalIntegerWidth>(Type.GetScalarWidth())); return {};
		case EPropertyTypeKind::U8: case EPropertyTypeKind::U16: case EPropertyTypeKind::U32: case EPropertyTypeKind::U64:
			if (!Private::UnsignedFits(Storage, Value.Unsigned))
				return Fail(Type.GetKind() == EPropertyTypeKind::Enum ? ECanonicalMapKeyError::EnumOutOfRange
					: ECanonicalMapKeyError::UnsignedOutOfRange, Type, Value);
			Writer.WriteUnsigned(Value.Unsigned, static_cast<ECanonicalIntegerWidth>(Type.GetScalarWidth())); return {};
		case EPropertyTypeKind::F32: Writer.WriteFloat32Bits(static_cast<uint32>(Value.FloatingBits)); return {};
		case EPropertyTypeKind::F64: Writer.WriteFloat64Bits(Value.FloatingBits); return {};
		case EPropertyTypeKind::String: Writer.WriteString(Value.Text); return {};
		case EPropertyTypeKind::Name: Writer.WriteName(Value.Text, Value.NameNumber); return {};
		case EPropertyTypeKind::Guid: Writer.WriteGuid(Value.Guid); return {};
		case EPropertyTypeKind::Byte:
			if (Value.Unsigned > std::numeric_limits<uint8>::max())
				return Fail(ECanonicalMapKeyError::ByteOutOfRange, Type, Value);
			Writer.WriteUnsigned(Value.Unsigned, ECanonicalIntegerWidth::One); return {};
		default: return Fail(ECanonicalMapKeyError::UnsupportedType, Type, Value);
		}
	}

	auto FCanonicalMapKeyWriter::WriteType(ECanonicalMapKeyKind Kind) -> void
	{
		Bytes.push_back(static_cast<std::byte>(Kind));
	}

	auto FCanonicalMapKeyWriter::WriteBool(bool Value) -> void
	{
		Bytes.push_back(Value ? std::byte{1} : std::byte{0});
	}

	auto FCanonicalMapKeyWriter::WriteSigned(int64 Value, ECanonicalIntegerWidth Width) -> void
	{
		switch (Width)
		{
		case ECanonicalIntegerWidth::One: AppendSortableInteger(Bytes, static_cast<int8>(Value)); break;
		case ECanonicalIntegerWidth::Two: AppendSortableInteger(Bytes, static_cast<int16>(Value)); break;
		case ECanonicalIntegerWidth::Four: AppendSortableInteger(Bytes, static_cast<int32>(Value)); break;
		case ECanonicalIntegerWidth::Eight: AppendSortableInteger(Bytes, Value); break;
		}
	}

	auto FCanonicalMapKeyWriter::WriteUnsigned(uint64 Value, ECanonicalIntegerWidth Width) -> void
	{
		switch (Width)
		{
		case ECanonicalIntegerWidth::One: AppendSortableInteger(Bytes, static_cast<uint8>(Value)); break;
		case ECanonicalIntegerWidth::Two: AppendSortableInteger(Bytes, static_cast<uint16>(Value)); break;
		case ECanonicalIntegerWidth::Four: AppendSortableInteger(Bytes, static_cast<uint32>(Value)); break;
		case ECanonicalIntegerWidth::Eight: AppendSortableInteger(Bytes, Value); break;
		}
	}

	auto FCanonicalMapKeyWriter::WriteFloat32Bits(uint32 Bits) -> void
	{
		AppendSortableFloatBits(Bytes, Bits);
	}

	auto FCanonicalMapKeyWriter::WriteFloat64Bits(uint64 Bits) -> void
	{
		AppendSortableFloatBits(Bytes, Bits);
	}

	auto FCanonicalMapKeyWriter::WriteString(std::string_view Value) -> void
	{
		AppendBigEndian(Bytes, static_cast<uint64>(Value.size()));
		const auto ValueBytes = std::as_bytes(std::span(Value));
		Bytes.insert(Bytes.end(), ValueBytes.begin(), ValueBytes.end());
	}

	auto FCanonicalMapKeyWriter::WriteName(std::string_view PlainName, uint32 Number) -> void
	{
		AppendBigEndian(Bytes, static_cast<uint64>(PlainName.size()));
		for (const char C : PlainName) Bytes.push_back(static_cast<std::byte>(StringUtils::ToLowerAscii(C)));
		AppendBigEndian(Bytes, Number);
	}

	auto FCanonicalMapKeyWriter::WriteGuid(const FGuid& Value) -> void
	{
		AppendBigEndian(Bytes, Value.A);
		AppendBigEndian(Bytes, Value.B);
		AppendBigEndian(Bytes, Value.C);
		AppendBigEndian(Bytes, Value.D);
	}

	auto FCanonicalMapKeyWriter::WriteStructField(uint32 Ordinal, uint32 ArrayIndex) -> void
	{
		AppendBigEndian(Bytes, Ordinal);
		AppendBigEndian(Bytes, ArrayIndex);
	}

	auto BuildCanonicalMapKeyToken(FPropertyTypeName Type, const FSerializedValue& Value,
		FByteBuffer& OutToken) -> std::expected<void, FCanonicalMapKeyError>
	{
		if (Type.IsEmpty()) return std::unexpected(FCanonicalMapKeyError{ECanonicalMapKeyError::UnsupportedType});
		FCanonicalMapKeyWriter Writer;
		if (auto Result = Private::AppendCanonicalMapKey(Type, Value, Writer); !Result) return Result;
		OutToken = Writer.TakeBytes();
		return {};
	}

	auto ToString(const FCanonicalMapKeyError& Error) -> std::string
	{
		switch (Error.Code)
		{
		case ECanonicalMapKeyError::None: return {};
		case ECanonicalMapKeyError::TransformComponentCount: return "CanonicalMapKeyInvalidValue: transform component count is invalid.";
		case ECanonicalMapKeyError::IntrinsicLayout: return "CanonicalMapKeyInvalidValue: intrinsic layout or component count is invalid.";
		case ECanonicalMapKeyError::StructFieldCount: return "CanonicalMapKeyInvalidValue: struct fields do not match their type.";
		case ECanonicalMapKeyError::FixedArrayShape: return "CanonicalMapKeyInvalidValue: fixed-array field shape is invalid.";
		case ECanonicalMapKeyError::UnsupportedType: return "CanonicalMapKeyUnsupported: value type is not canonicalizable.";
		case ECanonicalMapKeyError::SignedOutOfRange: return "CanonicalMapKeyInvalidValue: signed value is out of range.";
		case ECanonicalMapKeyError::UnsignedOutOfRange: return "CanonicalMapKeyInvalidValue: unsigned value is out of range.";
		case ECanonicalMapKeyError::ByteOutOfRange: return "CanonicalMapKeyInvalidValue: byte value is out of range.";
		case ECanonicalMapKeyError::EnumOutOfRange: return "CanonicalMapKeyInvalidValue: enum value is out of range.";
		}
		return {};
	}
}
