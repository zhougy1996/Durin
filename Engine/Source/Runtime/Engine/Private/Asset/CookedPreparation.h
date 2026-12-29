#pragma once
#include "CoreMinimal.h"
#include "Asset/Cook.h"
#include "DObject/PackageCapture.h"

namespace Durin::AssetPrivate
{
	ENGINE_API auto CaptureCookedLinker(DPackage* Package, ObjectPackage::FLinkerTables& Linker,
		const FCookPackagePreparationOptions& Preparation, FCookPackagePreparationReport& Report,
		const FAssetPackageSerializationOptions& Serialization) -> FObjectCookResult;

	enum class EPollStatus : uint8 { Success, Error, Incomplete };
	class ENGINE_API FPackageCookPreparation
	{
	public:
		FPackageCookPreparation() = default;
		~FPackageCookPreparation();
		FPackageCookPreparation(const FPackageCookPreparation&) = delete;
		auto operator=(const FPackageCookPreparation&) -> FPackageCookPreparation& = delete;
		auto Begin(DPackage* Package, const FCookPackagePreparationOptions& Options,
			std::span<DObject* const> Exports, FCookPackagePreparationReport& Report) -> FObjectCookResult;
		auto Poll() -> EPollStatus;
		auto Cancel() -> void;
		auto Validate(DPackage* Package) const -> FObjectCookResult;
		auto GetResult() const -> const FObjectCookResult& { return Result; }
	private:
		DPackage* Package = nullptr;
		FCookPackagePreparationOptions Options;
		FCookPackagePreparationReport* Report = nullptr;
		std::vector<DObject*> Objects;
		std::vector<std::shared_ptr<FCookedPlatformData>> Operations;
		const ITargetPlatform* Platform = nullptr;
		FObjectCookResult Result;
		bool bComplete = false;
	};
}
