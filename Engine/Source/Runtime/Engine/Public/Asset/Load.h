#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"

#include "EngineAPI.h"
#include "AssetRegistry/Catalog.h"
#include "Asset/CookedAsset.h"
#include "AssetRegistry/PackageTypes.h"
#include "DObject/AssetPath.h"
#include "DObject/DObjectFwd.h"
#include "DObject/SoftObjectPtr.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Guid.h"

namespace Durin
{
	enum class EObjectLoadFlags : uint8
	{
		None = 0,
		NoWarn = 1 << 0,
		Quiet = 1 << 1,
	};
	ENUM_CLASS_FLAGS(EObjectLoadFlags);

	// Nullable observations. No new GC owner.
	// The optional error is reset for every call, including success/resident paths.
	[[nodiscard]] ENGINE_API auto LoadPackage(const FPackagePath& Path,
		std::optional<UnifiedError::FError>* OutError = nullptr) -> DPackage*;

	// Ordinary object loads warn on failure unless NoWarn or Quiet is set.
	[[nodiscard]] ENGINE_API auto LoadObject(const FSoftObjectPath& Path,
		const DClass* ExpectedClass, EObjectLoadFlags Flags = EObjectLoadFlags::None) -> DObject*;
	[[nodiscard]] ENGINE_API auto LoadObject(const FTopLevelAssetPath& Path,
		const DClass* ExpectedClass, EObjectLoadFlags Flags = EObjectLoadFlags::None) -> DObject*;

	// Diagnostic overloads leave presentation to the caller.
	[[nodiscard]] ENGINE_API auto LoadObject(const FSoftObjectPath& Path,
		const DClass* ExpectedClass, std::optional<UnifiedError::FError>* OutError) -> DObject*;
	[[nodiscard]] ENGINE_API auto LoadObject(const FTopLevelAssetPath& Path,
		const DClass* ExpectedClass, std::optional<UnifiedError::FError>* OutError) -> DObject*;

	template<typename T>
	[[nodiscard]] auto LoadObject(const FSoftObjectPath& Path,
		EObjectLoadFlags Flags = EObjectLoadFlags::None) -> T*
	{
		static_assert(std::is_base_of_v<DObject, T>);
		return static_cast<T*>(LoadObject(Path, T::StaticClass(), Flags));
	}

	template<typename T>
	[[nodiscard]] auto LoadObject(const FTopLevelAssetPath& Path,
		EObjectLoadFlags Flags = EObjectLoadFlags::None) -> T*
	{
		static_assert(std::is_base_of_v<DObject, T>);
		return static_cast<T*>(LoadObject(Path, T::StaticClass(), Flags));
	}

	template<typename T>
	[[nodiscard]] auto LoadObject(const FSoftObjectPath& Path,
		std::optional<UnifiedError::FError>* OutError) -> T*
	{
		static_assert(std::is_base_of_v<DObject, T>);
		return static_cast<T*>(LoadObject(Path, T::StaticClass(), OutError));
	}

	template<typename T>
	[[nodiscard]] auto LoadObject(const FTopLevelAssetPath& Path,
		std::optional<UnifiedError::FError>* OutError) -> T*
	{
		static_assert(std::is_base_of_v<DObject, T>);
		return static_cast<T*>(LoadObject(Path, T::StaticClass(), OutError));
	}

	ENGINE_API auto IsPackageLoading(const FPackagePath& Path) -> bool;
	ENGINE_API auto FindResidentPackage(const FPackagePath& Path) -> DPackage*;
	// Drain requests and retire file resources. Hosts release object owners and run GC before restarting.
	ENGINE_API auto ShutdownAssetRuntime() -> void;
	// Host bootstrap: select the final domain before InitializeDObjectClasses constructs CDOs.
	// Running initialization is idempotent only for the same configuration.
	ENGINE_API auto InitializeAssetRuntime(
		FAssetRuntimeConfiguration Configuration = FAssetRuntimeConfiguration::Authored()
	)
		-> std::expected<void, UnifiedError::FError>;
	// Requires a successful initialization; retains the last configuration after shutdown.
	ENGINE_API auto GetAssetRuntimeConfiguration()
		-> const FAssetRuntimeConfiguration&;
} // namespace Durin
