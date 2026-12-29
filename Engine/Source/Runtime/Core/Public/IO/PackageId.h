#pragma once

#include "CoreAPI.h"
#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"

namespace Durin
{
	class FName;

	// Stable logical name hash. A path remains necessary to disambiguate collisions.
	class FPackageId
	{
	public:
		constexpr FPackageId() = default;
		static CORE_API auto FromName(const FName& Name) -> FPackageId;

		constexpr auto IsValid() const -> bool { return Id != 0; }
		constexpr auto Value() const -> uint64 { return Id; }
		constexpr auto operator==(const FPackageId&) const -> bool = default;

	private:
		explicit constexpr FPackageId(uint64 Value) : Id(Value) {}
		uint64 Id = 0;
	};
}

template<> struct std::hash<Durin::FPackageId>
{
	auto operator()(Durin::FPackageId Id) const noexcept -> size_t { return std::hash<uint64>{}(Id.Value()); }
};
