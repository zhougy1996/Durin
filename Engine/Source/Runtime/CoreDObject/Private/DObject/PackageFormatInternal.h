#pragma once

#include "CoreMinimal.h"

#include "DObject/PackageFormat.h"

namespace Durin::ObjectPackage::Private
{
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
	static_assert(static_cast<uint8>(EValueKind::BulkData) < TypeKindMask);

	inline auto HasTypeName(EValueKind Kind) -> bool
	{
		return Kind == EValueKind::Struct || Kind == EValueKind::Enum
			|| Kind == EValueKind::HardReference || Kind == EValueKind::SoftReference;
	}

	inline auto HasTypeNumber(EValueKind Kind) -> bool
	{
		return Kind == EValueKind::Struct || Kind == EValueKind::Enum
			|| Kind == EValueKind::Intrinsic || Kind == EValueKind::FixedArray;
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

	inline auto NameIndex(const std::vector<std::string>& Names, std::string_view Name) -> uint32
	{
		if (Name.empty()) return 0;
		const auto It = std::lower_bound(Names.begin(), Names.end(), Name, BytewiseLess);
		return It == Names.end() || *It != Name ? 0 : static_cast<uint32>(It - Names.begin() + 1);
	}

	// Both codecs call this only after checking the value tree. Container
	// indices are irrelevant to field admission, so aliases share one use.
	template<class Remap>
	auto CollectDependencies(const FPackageExport& Export, const std::vector<std::string>& Names,
		bool bCooked, uint32 Source, Remap MapIndex, uint64& Remaining,
		std::set<FExportDependency>& Out) -> bool
	{
		FExportDependency Use;
		auto Visit = [&](auto&& Self, const FSerializedValue& Value, FPropertyTypeName Type,
			const FPropertyTag* Field, EUseStep Step) -> bool {
			if (!bCooked)
			{
				if (Field) Use.Route.push_back({Field->bNative ? EUseStep::Native : EUseStep::Reflected,
					NameIndex(Names, Field->DeclaringType), NameIndex(Names, Field->FieldName), Type});
				else Use.Route.push_back({Step});
			}
			switch (Type.GetKind())
			{
			case EValueKind::HardReference:
				if (!Value.Reference.IsNull())
				{
					if (!MapIndex(Value.Reference, Use.Target)) return false;
					if (bCooked && Use.Target.IsExport() && Use.Target.GetTableIndex() == Source) break;
					if (Out.insert(Use).second)
					{
						if (!Remaining) return false;
						--Remaining;
					}
				}
				break;
			case EValueKind::Struct:
				for (const auto& Child : Value.Properties)
					if (!Self(Self, Child.Value, Child.Type, &Child, EUseStep::Reflected)) return false;
				break;
			case EValueKind::FixedArray:
			case EValueKind::Array:
			case EValueKind::Map:
				for (size_t I = 0; I < Value.Elements.size(); ++I)
				{
					const bool Map = Type.GetKind() == EValueKind::Map;
					const int32 Side = Map ? int32(I % 2) : 0;
					if (!Self(Self, Value.Elements[I], Type.GetParameter(Side), nullptr,
						!Map ? EUseStep::Element : Side ? EUseStep::Value : EUseStep::Key)) return false;
				}
				break;
			default: break;
			}
			if (!bCooked) Use.Route.pop_back();
			return true;
		};
		for (const auto& Field : Export.Properties)
			if (!Visit(Visit, Field.Value, Field.Type, &Field, EUseStep::Reflected)) return false;
		return true;
	}

	inline auto SignedFits(EValueKind Kind, int64 Value) -> bool
	{
		switch (Kind)
		{
		case EValueKind::I8: return Value >= std::numeric_limits<int8>::min() && Value <= std::numeric_limits<int8>::max();
		case EValueKind::I16: return Value >= std::numeric_limits<int16>::min() && Value <= std::numeric_limits<int16>::max();
		case EValueKind::I32: return Value >= std::numeric_limits<int32>::min() && Value <= std::numeric_limits<int32>::max();
		case EValueKind::I64: return true;
		default: return false;
		}
	}

	inline auto UnsignedFits(EValueKind Kind, uint64 Value) -> bool
	{
		switch (Kind)
		{
		case EValueKind::U8: return Value <= std::numeric_limits<uint8>::max();
		case EValueKind::U16: return Value <= std::numeric_limits<uint16>::max();
		case EValueKind::U32: return Value <= std::numeric_limits<uint32>::max();
		case EValueKind::U64: return true;
		default: return false;
		}
	}

	inline auto IsValidUtf8(std::string_view Value) -> bool
	{
		for (size_t Index = 0; Index < Value.size();)
		{
			const uint8 Lead = static_cast<uint8>(Value[Index++]);
			if (Lead < 0x80) continue;
			uint32 Code = 0;
			size_t Continuations = 0;
			if ((Lead & 0xe0) == 0xc0) { Code = Lead & 0x1f; Continuations = 1; }
			else if ((Lead & 0xf0) == 0xe0) { Code = Lead & 0x0f; Continuations = 2; }
			else if ((Lead & 0xf8) == 0xf0) { Code = Lead & 0x07; Continuations = 3; }
			else return false;
			if (Index + Continuations > Value.size()) return false;
			for (size_t Part = 0; Part < Continuations; ++Part)
			{
				const uint8 Next = static_cast<uint8>(Value[Index++]);
				if ((Next & 0xc0) != 0x80) return false;
				Code = (Code << 6) | (Next & 0x3f);
			}
			if ((Continuations == 1 && Code < 0x80) || (Continuations == 2 && Code < 0x800)
				|| (Continuations == 3 && Code < 0x10000) || Code > 0x10ffff
				|| (Code >= 0xd800 && Code <= 0xdfff)) return false;
		}
		return true;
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
