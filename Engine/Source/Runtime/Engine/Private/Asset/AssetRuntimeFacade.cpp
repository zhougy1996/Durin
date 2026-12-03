#include "AssetRuntimeStateInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Load.h"

#include "DObject/Package.h"
#include "DObject/SoftObjectPathServices.h"
#include "Asset/PackageRemoval.h"
#include "Logging/LogMacros.h"

namespace Durin
{
	class FStrongObjectPtr;
	namespace
	{
		auto LoadObjectWithWarning(const auto& Path, const DClass* ExpectedClass,
			EObjectLoadFlags Flags) -> DObject*
		{
			const bool bWarn = !EnumHasAnyFlags(Flags, EObjectLoadFlags::NoWarn | EObjectLoadFlags::Quiet);
			std::optional<UnifiedError::FError> Error;
			DObject* Object = LoadObject(Path, ExpectedClass, nullptr, bWarn ? &Error : nullptr);
			if (Error)
				DURIN_WARN_CATEGORY("AssetSystem", "Object load failed: {}", Error->ToString());
			return Object;
		}

		struct FSoftObjectPathRegistration
		{
			FSoftObjectPathRegistration()
			{
				Private::SetSoftObjectPathOperations({
					.Resolve = [](const FSoftObjectPath& Path, const DClass* ExpectedClass, DObject* Cached) {
						return FAssetRuntimeState::Get().GetLoadService().FindLoadedObject(Path, ExpectedClass, Cached);
					},
					.Load = [](const FSoftObjectPath& Path, const DClass* ExpectedClass) {
						return LoadObject(Path, ExpectedClass, EObjectLoadFlags::NoWarn);
					}});
			}
			~FSoftObjectPathRegistration() { Private::SetSoftObjectPathOperations({}); }
		} GSoftObjectPathRegistration;
	}

	auto LoadPackage(const FPackagePath& Path, FAssetLoadReport* OutReport,
		std::optional<UnifiedError::FError>* OutError) -> DPackage*
	{
		if (OutError) OutError->reset();
		auto Result = FAssetRuntimeState::Get().GetLoadService().LoadPackageDetailed(Path, OutReport);
		if (!Result && OutError)
			*OutError = std::move(Result.error());
		return Result.value_or(nullptr);
	}

	auto LoadObject(const FSoftObjectPath& Path, const DClass* ExpectedClass, EObjectLoadFlags Flags) -> DObject*
	{
		return LoadObjectWithWarning(Path, ExpectedClass, Flags);
	}

	auto LoadObject(const FTopLevelAssetPath& Path, const DClass* ExpectedClass, EObjectLoadFlags Flags) -> DObject*
	{
		return LoadObjectWithWarning(Path, ExpectedClass, Flags);
	}

	auto LoadObject(const FSoftObjectPath& Path, const DClass* ExpectedClass,
		FAssetLoadReport* OutReport, std::optional<UnifiedError::FError>* OutError) -> DObject*
	{
		if (OutError) OutError->reset();
		auto Result = FAssetRuntimeState::Get().GetLoadService().LoadObjectDetailed(Path, ExpectedClass, OutReport);
		if (!Result && OutError)
			*OutError = std::move(Result.error());
		return Result.value_or(nullptr);
	}

	auto LoadObject(const FTopLevelAssetPath& Path, const DClass* ExpectedClass,
		FAssetLoadReport* OutReport, std::optional<UnifiedError::FError>* OutError) -> DObject*
	{
		if (OutError) OutError->reset();
		if (OutReport) *OutReport = {};
		FSoftObjectPath ObjectPath;
		if (!FSoftObjectPath::TryCreate(Path, std::span<const std::string>{}, ObjectPath))
		{
			if (OutError) OutError->emplace(AssetLoadErrors::InvalidPath,
				"A top-level asset load requires a valid exact asset path.");
			return nullptr;
		}
		return LoadObject(ObjectPath, ExpectedClass, OutReport, OutError);
	}

	auto SavePackageDetailed(DPackage* Package, const FAssetPackageSaveArgs& Args) -> FSavePackageResult
	{
		return FAssetRuntimeState::Get().GetMutationCoordinator().SavePackage(Package, Args);
	}

	auto SavePackage(DPackage* Package, const FAssetPackageSaveArgs& Args) -> bool
	{
		return SavePackageDetailed(Package, Args).Succeeded();
	}

	auto IsPackageLoading(const FPackagePath& Path) -> bool
	{
		return FAssetRuntimeState::Get().GetLoadService().IsPackageLoading(Path);
	}

	auto ReleasePackagesForRemoval(
		std::span<const FPackageData> Packages, uint64 ExpectedRevision,
			std::span<const FStrongObjectPtr* const> ExcludedOwners, bool bAllowDirty) -> std::expected<void, UnifiedError::FError>
	{
		return FAssetRuntimeState::Get().GetMutationCoordinator()
			.ReleasePackagesForRemoval(Packages, ExpectedRevision, ExcludedOwners, bAllowDirty);
	}

	auto PublishPackageRemoval(
		std::span<const FPackageData> Packages, uint64 ExpectedRevision) -> std::expected<void, UnifiedError::FError>
	{
		return FAssetRuntimeState::Get().GetMutationCoordinator()
			.PublishPackageRemoval(Packages, ExpectedRevision);
	}

	auto FindResidentPackage(const FPackagePath& Path) -> DPackage*
	{
		return FAssetRuntimeState::Get().GetLoadService().FindResidentPackage(Path);
	}

	auto ShutdownAssetRuntime() -> void
	{
		FAssetRuntimeState::Get().Shutdown();
	}

	auto InitializeAssetRuntime(
		FAssetRuntimeConfiguration Configuration) -> std::expected<void, UnifiedError::FError>
	{
		return FAssetRuntimeState::Get().Initialize(std::move(Configuration));
	}

	auto GetAssetRuntimeConfiguration() -> const FAssetRuntimeConfiguration&
	{
		return FAssetRuntimeState::Get().GetRuntimeConfiguration();
	}
}
