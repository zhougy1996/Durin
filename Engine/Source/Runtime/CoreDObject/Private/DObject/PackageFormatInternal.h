#pragma once

#include "CoreMinimal.h"

#include "DObject/PackageFormat.h"
#include "Serialization/MemoryArchive.h"

namespace Durin::ObjectPackage::Private
{
	struct FDetachedOrder;

	struct FLinkerSave
	{
		const FLinkerTables* Source = nullptr;
		std::vector<std::string> Names;
		std::vector<FCustomVersion> CustomVersions;
		FDetachedOrder* Detached = nullptr;
		std::vector<std::string> ExportPaths;
		std::set<FPackagePath> CookImports;
		FMemoryWriter* Main = nullptr;
		FMemoryWriter* Bulk = nullptr;
		FPackageWriterResult Diagnostic;
		std::function<bool(uint32)> SerializeExport;

		auto BeginField(const FPropertyTag& Tag, uint64& Position) -> bool;
		auto EndField(uint64 Position) -> void;
		auto WriteBulk(const FSerializedValue& Value, FByteView Payload, FXxHash128 Hash, const std::string& Path) -> bool;
		auto TransferLeaf(FPropertyTypeName Type, const FSerializedValue& Value) -> bool;
		auto Save(const FLinkerTables& Tables, FByteBuffer& Bytes, FByteBuffer& External,
			FPackageMetadata* Registry) -> FPackageWriterResult;
	};

	// The enclosing codec owns this scratch buffer and discards it on failure.
	auto AppendCanonicalMapKey(FPropertyTypeName Type, const FSerializedValue& Value,
		FCanonicalMapKeyWriter& Writer) -> std::expected<void, FCanonicalMapKeyError>;

	inline auto CompareKeyTokens(FByteView A, FByteView B) -> std::strong_ordering
	{
		const auto Prefix = std::memcmp(A.data(), B.data(), std::min(A.size(), B.size()));
		return Prefix ? Prefix <=> 0 : A.size() <=> B.size();
	}

	inline auto BytewiseLess(std::string_view Left, std::string_view Right) -> bool
	{
		return std::lexicographical_compare(Left.begin(), Left.end(), Right.begin(), Right.end(),
			[](char A, char B) { return static_cast<uint8>(A) < static_cast<uint8>(B); });
	}

	// The high two bits encode the parameter count.
	inline constexpr uint8 TypeKindMask = 0x3f;
	static_assert(static_cast<uint8>(EPropertyTypeKind::BulkData) < TypeKindMask);

	inline auto HasTypeName(EPropertyTypeKind Kind) -> bool
	{
		return Kind == EPropertyTypeKind::Struct || Kind == EPropertyTypeKind::Enum
			|| Kind == EPropertyTypeKind::HardReference || Kind == EPropertyTypeKind::SoftReference;
	}

	inline auto HasTypeNumber(EPropertyTypeKind Kind) -> bool
	{
		return Kind == EPropertyTypeKind::Struct || Kind == EPropertyTypeKind::Enum
			|| Kind == EPropertyTypeKind::Intrinsic || Kind == EPropertyTypeKind::FixedArray;
	}

	inline auto FieldLess(const FPropertyTag& A, const FPropertyTag& B) -> bool
	{
		if (A.DeclaringType != B.DeclaringType) return BytewiseLess(A.DeclaringType, B.DeclaringType);
		return BytewiseLess(A.FieldName, B.FieldName);
	}

	inline auto SortedProperties(std::span<const FPropertyTag> Tags) -> std::vector<const FPropertyTag*>
	{
		std::vector<const FPropertyTag*> Result;
		Result.reserve(Tags.size());
		for (const auto& Tag : Tags) Result.push_back(&Tag);
		std::ranges::sort(Result, [](const FPropertyTag* A, const FPropertyTag* B)
		{
			return FieldLess(*A, *B);
		});
		return Result;
	}

	inline auto SignedFits(EPropertyTypeKind Kind, int64 Value) -> bool
	{
		switch (Kind)
		{
		case EPropertyTypeKind::I8: return Value >= std::numeric_limits<int8>::min() && Value <= std::numeric_limits<int8>::max();
		case EPropertyTypeKind::I16: return Value >= std::numeric_limits<int16>::min() && Value <= std::numeric_limits<int16>::max();
		case EPropertyTypeKind::I32: return Value >= std::numeric_limits<int32>::min() && Value <= std::numeric_limits<int32>::max();
		case EPropertyTypeKind::I64: return true;
		default: return false;
		}
	}

	inline auto UnsignedFits(EPropertyTypeKind Kind, uint64 Value) -> bool
	{
		switch (Kind)
		{
		case EPropertyTypeKind::U8: return Value <= std::numeric_limits<uint8>::max();
		case EPropertyTypeKind::U16: return Value <= std::numeric_limits<uint16>::max();
		case EPropertyTypeKind::U32: return Value <= std::numeric_limits<uint32>::max();
		case EPropertyTypeKind::U64: return true;
		default: return false;
		}
	}

	inline auto CanonicalFloat32(uint32 Bits) -> uint32
	{
		return (Bits & 0x7f800000u) == 0x7f800000u && (Bits & 0x007fffffu) != 0
			? 0x7fc00000u : Bits;
	}

	inline auto CanonicalFloat64(uint64 Bits) -> uint64
	{
		return (Bits & 0x7ff0000000000000ull) == 0x7ff0000000000000ull
			&& (Bits & 0x000fffffffffffffull) != 0 ? 0x7ff8000000000000ull : Bits;
	}
}
