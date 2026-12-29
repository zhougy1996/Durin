#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Delegates/Delegate.h"
#include "DObject/Object.h"
#include "DObject/ObjectPtr.h"
#include "DObject/SoftObjectPtr.h"
#include "Math/Transform.h"
#include "Misc/Guid.h"

#include "LevelStreaming.gen.h"

namespace Durin
{
	class DWorld;
	class DLevel;
	class FStreamableHandle;
	DECLARE_MULTICAST_DELEGATE(FLevelStreamingEvent);

	DENUM()
	enum class ELevelPlacementTarget : uint8 { Unloaded, LoadedHidden, Visible, VisibleAtStartup };

	DCLASS()
	class DLevelStreaming : public DObject
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DLevelStreaming(const FObjectInitializer& Initializer);
		auto GetInstanceId() const -> const FGuid& { return InstanceId; }
		auto GetWorldAsset() const -> const TSoftObjectPtr<DWorld>& { return WorldAsset; }
		auto GetLevelTransform() const -> const FTransform& { return LevelTransform; }
		auto GetInitialTarget() const -> ELevelPlacementTarget { return InitialTarget; }
		ENGINE_API auto SetWorldAsset(const TSoftObjectPtr<DWorld>& Asset) -> bool;
		ENGINE_API auto SetLevelTransform(const FTransform& Transform) -> bool;
		ENGINE_API auto SetInitialTarget(ELevelPlacementTarget Target) -> bool;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;

		enum class ECurrentState : uint8 { Unloaded, Loading, LoadedNotVisible, MakingVisible, LoadedVisible, MakingInvisible, FailedToLoad };
		auto GetCurrentState() const -> ECurrentState { return State; }
		auto IsLevelVisible() const -> bool { return State == ECurrentState::LoadedVisible; }
		auto IsLevelLoaded() const -> bool { return GetLoadedLevel() != nullptr; }
		auto IsRequiredAtStartup() const -> bool { return InitialTarget == ELevelPlacementTarget::VisibleAtStartup; }
		auto ShouldBeLoaded() const -> bool { return LoadRequested.value_or(InitialTarget != ELevelPlacementTarget::Unloaded); }
		auto ShouldBeVisible() const -> bool { return VisibilityRequested.value_or(InitialTarget == ELevelPlacementTarget::Visible || IsRequiredAtStartup()); }
		ENGINE_API auto SetShouldBeLoaded(bool bLoaded) -> void;
		ENGINE_API auto SetShouldBeVisible(bool bVisible) -> void;
		auto GetLastError() const -> const std::string& { return LastError; }
		FLevelStreamingEvent OnLevelLoaded, OnLevelShown, OnLevelHidden, OnLevelUnloaded;
		ENGINE_API auto GetLoadedLevel() const -> DLevel*;
		auto DetermineTargetState() const -> ELevelPlacementTarget
		{
			// Finish an association already started by the World before reconsidering demand.
			if (State == ECurrentState::MakingVisible) return ELevelPlacementTarget::Visible;
			if (State == ECurrentState::MakingInvisible) return ELevelPlacementTarget::LoadedHidden;
			if (!ShouldBeLoaded()) return ELevelPlacementTarget::Unloaded;
			return ShouldBeVisible() ? ELevelPlacementTarget::Visible : ELevelPlacementTarget::LoadedHidden;
		}

	private:
		friend class DWorld;
		friend class DWorldPartitionStreamingPolicy;
		friend class FWorldPartitionCook;
		DPROPERTY(ReadOnly, NonTransactional)
		FGuid InstanceId;
		DPROPERTY(ReadOnly)
		TSoftObjectPtr<DWorld> WorldAsset;
		DPROPERTY()
		FTransform LevelTransform;
		DPROPERTY(ReadOnly)
		ELevelPlacementTarget InitialTarget = ELevelPlacementTarget::Unloaded;

		auto BeginPlacementEdit() -> bool;
		enum class EUpdateMode { Incremental, Startup, BlockingStartup };
		enum class EAdmission { Load, Activate };
		using FTryAdmit = std::function<bool(EAdmission)>;
		auto UpdateStreamingState(DWorld& Host, EUpdateMode Mode = EUpdateMode::Incremental,
			const FTryAdmit& TryAdmit = {}) -> void;
		auto RequestLevel(DWorld& Host, bool bBlock) -> void;
		auto SetLoadedWorld(DWorld& World) -> void;
		auto Show(DWorld& Host, bool bConsiderTimeLimit = false) -> void;
		auto Hide(DWorld& Host, bool bConsiderTimeLimit = false) -> void;
		auto Unload(DWorld& Host) -> void;
		auto Retire(DWorld& Host) -> void;
		std::optional<bool> LoadRequested, VisibilityRequested;
		ECurrentState State = ECurrentState::Unloaded;
		std::string LastError;
		std::shared_ptr<FStreamableHandle> Residency;
		DPROPERTY(Transient, NonTransactional)
		TObjectPtr<DWorld> InstanceWorld;
	};
}
