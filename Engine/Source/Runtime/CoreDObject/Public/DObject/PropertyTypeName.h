#pragma once

#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"

#include "Misc/Name.h"

namespace Durin
{
	inline constexpr uint32 PropertyTypeMaxDepth = 64;
	inline constexpr uint32 PropertyTypeMaxNodes = 1'048'575;
	inline constexpr uint32 PropertyTypeMaxNameBytes = 1024 * 1024;
	inline constexpr uint32 PropertyTypeMaxArrayDim = 1'048'575;

	enum class EPropertyTypeKind : uint8
	{
		Bool,
		I8,
		I16,
		I32,
		I64,
		U8,
		U16,
		U32,
		U64,
		F32,
		F64,
		String,
		Name,
		Guid,
		Enum,
		Intrinsic,
		Struct,
		FixedArray,
		Array,
		Map,
		HardReference,
		SoftReference,
		Byte,
		Bytes,
		BulkData,
	};

	// Process-local identity. Serialize the description and never the index.
	class FPropertyTypeName
	{
	public:
		// Returns an empty handle on invalid input. Children are ordered container parameters.
		[[nodiscard]] COREDOBJECT_API static auto TryIntern(EPropertyTypeKind Kind,
			std::string_view QualifiedName = {}, uint64 Parameter = 0,
			std::span<const FPropertyTypeName> Children = {}) -> FPropertyTypeName;

		template<typename T>
		static consteval auto NumericKind() -> EPropertyTypeKind
		{
			using K = EPropertyTypeKind;
			static_assert(std::is_arithmetic_v<T> && !std::is_same_v<T, bool> && sizeof(T) <= 8);
			if constexpr (std::is_floating_point_v<T>) return sizeof(T) == 4 ? K::F32 : K::F64;
			if constexpr (sizeof(T) == 1) return std::is_signed_v<T> ? K::I8 : K::U8;
			if constexpr (sizeof(T) == 2) return std::is_signed_v<T> ? K::I16 : K::U16;
			if constexpr (sizeof(T) == 4) return std::is_signed_v<T> ? K::I32 : K::U32;
			return std::is_signed_v<T> ? K::I64 : K::U64;
		}

		template<typename T>
		static auto Scalar() -> FPropertyTypeName { return TryIntern(NumericKind<T>()); }
		static auto Enum(FName Name, EPropertyTypeKind Storage) -> FPropertyTypeName
		{
			return TryIntern(EPropertyTypeKind::Enum, Name.ToString(), static_cast<uint64>(Storage));
		}
		static auto Struct(FName Name, uint32 Version = 0) -> FPropertyTypeName
		{
			return TryIntern(EPropertyTypeKind::Struct, Name.ToString(), Version);
		}
		static auto Object(FName Name = {}) -> FPropertyTypeName { return TryIntern(EPropertyTypeKind::HardReference, Name.ToString()); }
		static auto SoftObject(FName Name = {}) -> FPropertyTypeName { return TryIntern(EPropertyTypeKind::SoftReference, Name.ToString()); }
		static auto Array(FPropertyTypeName Inner) -> FPropertyTypeName
		{
			return TryIntern(EPropertyTypeKind::Array, {}, 0, std::span(&Inner, 1));
		}
		static auto FixedArray(FPropertyTypeName Inner, uint32 Dimension) -> FPropertyTypeName
		{
			return TryIntern(EPropertyTypeKind::FixedArray, {}, Dimension, std::span(&Inner, 1));
		}
		static auto Map(FPropertyTypeName Key, FPropertyTypeName Value) -> FPropertyTypeName
		{
			return TryIntern(EPropertyTypeKind::Map, {}, 0, std::array{Key, Value});
		}

		auto GetStorageKind() const -> EPropertyTypeKind
		{
			const auto Kind = GetKind();
			return Kind == EPropertyTypeKind::Enum ? static_cast<EPropertyTypeKind>(GetNumericParameter()) : Kind;
		}
		auto IsNumeric() const -> bool
		{
			return !IsEmpty() && GetKind() >= EPropertyTypeKind::I8 && GetKind() <= EPropertyTypeKind::F64;
		}
		COREDOBJECT_API auto GetScalarWidth() const -> uint8;
		// Directional compatibility for native fields and detached schema catalogs.
		COREDOBJECT_API auto CanSerializeFrom(FPropertyTypeName Stored) const -> bool;
		static COREDOBJECT_API auto IntrinsicName(uint64 Layout) -> std::string_view;

		COREDOBJECT_API auto operator<=>(FPropertyTypeName Other) const -> std::strong_ordering;
		auto IsEmpty() const -> bool { return Index == 0; }
		auto operator==(const FPropertyTypeName&) const -> bool = default;

		// GetKind requires a nonempty handle. Name views remain valid across insertions.
		COREDOBJECT_API auto GetKind() const -> EPropertyTypeKind;
		COREDOBJECT_API auto GetQualifiedName() const -> const std::string&;
		COREDOBJECT_API auto GetNumericParameter() const -> uint64;
		COREDOBJECT_API auto GetParameterCount() const -> int32;
		COREDOBJECT_API auto GetParameters() const -> std::span<const FPropertyTypeName>;
		// An out-of-range parameter returns the empty handle.
		COREDOBJECT_API auto GetParameter(int32 ParamIndex) const -> FPropertyTypeName;

	private:
		uint32 Index = 0;
	};

	static_assert(sizeof(FPropertyTypeName) == sizeof(uint32));
}
