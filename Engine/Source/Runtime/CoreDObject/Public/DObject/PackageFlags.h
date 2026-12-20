#pragma once

#include "CoreMinimal.h"
#include "Misc/PackageFilePath.h"

namespace Durin
{
	// Distinguishes persistent asset packages from permanent compiled-in metadata packages.
	enum class EPackageFlags : uint8
	{
		None = 0,
		Asset = 1 << 0,
		Cpp = 1 << 1,
		// The live asset package has not completed its first persistent save.
		NewlyCreated = 1 << 2,
		// Session-only identity; never inferred from a world type or saved to disk.
		PlayInEditor = 1 << 3,
		Transient = 1 << 4,
		ContainsMap = 1 << 5,
		CookGenerated = 1 << 6,
	};
	ENUM_CLASS_FLAGS(EPackageFlags);

	inline constexpr EPackageFlags PersistentPackageFlags = EPackageFlags::ContainsMap | EPackageFlags::CookGenerated;

	inline auto IsMapEntry(EPackageFlags Flags) -> bool
	{
		return (Flags & PersistentPackageFlags) == EPackageFlags::ContainsMap;
	}

	inline auto PackageExtension(EPackageFlags Flags) -> EPackageExtension
	{
		return IsMapEntry(Flags)
			? EPackageExtension::Map : EPackageExtension::Asset;
	}
}
