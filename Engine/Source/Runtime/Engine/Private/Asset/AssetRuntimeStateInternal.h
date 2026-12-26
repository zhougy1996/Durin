#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "EngineAPI.h"

#include "AssetRuntimeServicesInternal.h"
#include "CookedAssetRegistry.h"
#include "DObject/ObjectLifecycle.h"
#include "Tasks/Task.h"
#include "Templates/AtomicSharedPtr.h"

namespace Durin
{
	class FPackageResourceRequest;
	// Owns the Engine Asset subsystem's private services and shared lifecycle.
	class FAssetRuntimeState
	{
	public:
		ENGINE_API static auto Get() -> FAssetRuntimeState&;

		ENGINE_API auto Initialize(FAssetRuntimeConfiguration Configuration)
			-> std::expected<void, UnifiedError::FError>;
		ENGINE_API auto StopAcceptingRequests() -> void;
		auto IsAcceptingRequests() const -> bool { return State == EState::Running; }
		ENGINE_API auto CheckRequestAdmission() const -> std::expected<void, Durin::UnifiedError::FError>;
		ENGINE_API auto Shutdown() -> void;
		auto TrackCookedTextureLoad(const std::shared_ptr<FPackageResourceRequest>& Request,
			Tasks::FTask Completion, std::function<void()> Cancel) -> void;
		auto GetRuntimeConfiguration() const -> const FAssetRuntimeConfiguration&
		{
			check(State != EState::Uninitialized);
			return RuntimeConfiguration;
		}

		auto FindCookedPackage(const FPackagePath& Path) const -> std::optional<AssetPrivate::FCookedPackageIdentity>;
		auto ValidateCookedPackage(const FPackagePath& Path, FXxHash128 Digest) const -> std::expected<void, UnifiedError::FError>;
		auto GetLoadService() -> FAssetLoadService& { return Loader; }
		auto GetLoadService() const -> const FAssetLoadService& { return Loader; }
		auto GetMutationCoordinator() -> FAssetMutationCoordinator& { return Mutations; }

	private:
		enum class EState : uint8 { Uninitialized, Running, Stopping, Stopped };
		FAssetRuntimeState();

		struct FCookedTextureLoad
		{
			std::weak_ptr<FPackageResourceRequest> Request;
			Tasks::FTask Completion;
			std::function<void()> Cancel;
		};
		std::vector<FCookedTextureLoad> CookedTextureLoads;

		FAssetRuntimeConfiguration RuntimeConfiguration =
			FAssetRuntimeConfiguration::Authored();
		EState State = EState::Uninitialized;
		TAtomicSharedPtr<const AssetPrivate::FCookedPackageIndex> CookedPackageIndex;
		FAssetLoadService Loader;
		FAssetMutationCoordinator Mutations;
		FObjectReferencePurgeRegistration PackageRetirement;
	};
}
