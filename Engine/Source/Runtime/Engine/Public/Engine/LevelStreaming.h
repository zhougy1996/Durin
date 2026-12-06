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
	enum class ELevelPlacementTarget : uint8 { Unloaded, LoadedHidden, Visible };

	DCLASS()
	class DLevelStreaming : public DObject
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DLevelStreaming(const FObjectInitializer& Initializer);
		DPROPERTY()
		FGuid InstanceId;
		DPROPERTY()
		TSoftObjectPtr<DWorld> WorldAsset;
		DPROPERTY()
		FTransform LevelTransform;
		ENGINE_API auto SetLevelTransform(const FTransform& Transform) -> void;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		DPROPERTY()
		ELevelPlacementTarget InitialTarget = ELevelPlacementTarget::Unloaded;

		enum class ECurrentState : uint8 { Unloaded, Loading, LoadedNotVisible, MakingVisible, LoadedVisible, MakingInvisible, FailedToLoad };
		auto GetCurrentState() const -> ECurrentState { return State; }
		auto IsLevelVisible() const -> bool { return State == ECurrentState::LoadedVisible; }
		auto IsLevelLoaded() const -> bool { return LoadedLevel.Get() != nullptr; }
		auto ShouldBeLoaded() const -> bool { return LoadRequested.value_or(InitialTarget != ELevelPlacementTarget::Unloaded); }
		auto ShouldBeVisible() const -> bool { return VisibilityRequested.value_or(InitialTarget == ELevelPlacementTarget::Visible); }
		ENGINE_API auto SetShouldBeLoaded(bool bLoaded) -> void;
		ENGINE_API auto SetShouldBeVisible(bool bVisible) -> void;
		auto GetLastError() const -> const std::string& { return LastError; }
		FLevelStreamingEvent OnLevelLoaded, OnLevelShown, OnLevelHidden, OnLevelUnloaded;
		auto GetLoadedLevel() const -> DLevel* { return LoadedLevel.Get(); }

	private:
		friend class DWorld;
		std::optional<bool> LoadRequested, VisibilityRequested;
		ECurrentState State = ECurrentState::Unloaded;
		std::string LastError;
		std::shared_ptr<FStreamableHandle> Residency;
		uint64 ActivationOrder = 0;
		DPROPERTY(Transient)
		TObjectPtr<DWorld> InstanceWorld;
		DPROPERTY(Transient)
		TObjectPtr<DLevel> LoadedLevel;
	};
}
