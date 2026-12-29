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

	DCLASS(Abstract)
	class DLevelStreaming : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DLevelStreaming(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto GetWorldAsset() const -> const TSoftObjectPtr<DWorld>& { return WorldAsset; }
		auto GetLevelTransform() const -> const FTransform& { return LevelTransform; }
		ENGINE_API virtual auto SetWorldAsset(const TSoftObjectPtr<DWorld>& Asset) -> bool;
		ENGINE_API auto SetLevelTransform(const FTransform& Transform) -> bool;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;

		enum class ECurrentState : uint8 { Unloaded, Loading, LoadedNotVisible, MakingVisible, LoadedVisible, MakingInvisible, FailedToLoad };
		auto GetCurrentState() const -> ECurrentState { return State; }
		auto IsLevelVisible() const -> bool { return State == ECurrentState::LoadedVisible; }
		auto IsLevelLoaded() const -> bool { return GetLoadedLevel() != nullptr; }
		virtual auto GetRequestedTarget() const -> ELevelPlacementTarget = 0;
		auto GetLastError() const -> const std::string& { return LastError; }
		FLevelStreamingEvent OnLevelLoaded, OnLevelShown, OnLevelHidden, OnLevelUnloaded;
		ENGINE_API auto GetLoadedLevel() const -> DLevel*;

	protected:
		virtual auto BeginPlacementEdit() -> bool { return false; }
		virtual auto GetPlaySource() const -> DWorld* { return nullptr; }
		virtual auto RequiresFullVisibility() const -> bool { return false; }
		virtual auto OnContentReleased() -> void {}
		auto ClearLoadFailure() -> void;

	private:
		friend class DWorld;
		friend class FWorldPartitionStreamingPolicy;
		DPROPERTY(ReadOnly)
		TSoftObjectPtr<DWorld> WorldAsset;
		DPROPERTY()
		FTransform LevelTransform;

		virtual auto ResetTarget() -> void = 0;
		enum class EUpdateMode { Incremental, Startup, BlockingStartup };
		enum class EAction { None, Load, Poll, Activate, ContinueActivation, Hide, Unload };
		auto GetNextAction() const -> EAction;
		auto CanAdvance(const DWorld& Host, EUpdateMode Mode, EAction Action) const -> bool;
		auto Advance(DWorld& Host, EUpdateMode Mode, EAction Action) -> bool;
		auto UpdateStreamingState(DWorld& Host, EUpdateMode Mode, auto Admit) -> void
		{
			// Opposing callbacks can revisit a start indefinitely.
			bool StartedLoad = false, StartedActivation = false;
			for (;;)
			{
				const auto Action = GetNextAction();
				if (!CanAdvance(Host, Mode, Action)) return;
				if (Action == EAction::Load || Action == EAction::Activate)
				{
					auto& Started = Action == EAction::Load ? StartedLoad : StartedActivation;
					if (Started || !Admit(Action)) return;
					Started = true;
				}
				if (!Advance(Host, Mode, Action)) return;
			}
		}
		auto UpdateStreamingState(DWorld& Host, EUpdateMode Mode = EUpdateMode::Incremental) -> void
		{
			UpdateStreamingState(Host, Mode, [](EAction) { return true; });
		}
		auto RequestLevel(DWorld& Host, bool bBlock) -> void;
		auto SetLoadedWorld(DWorld& World) -> void;
		auto Show(DWorld& Host, bool bConsiderTimeLimit = false) -> void;
		auto Hide(DWorld& Host, bool bConsiderTimeLimit = false) -> void;
		auto Unload(DWorld& Host) -> void;
		auto Retire(DWorld& Host) -> void;
		ECurrentState State = ECurrentState::Unloaded;
		std::string LastError;
		std::shared_ptr<FStreamableHandle> Residency;
		DPROPERTY(Transient, NonTransactional)
		TObjectPtr<DWorld> InstanceWorld;
	};

	DCLASS()
	class DLevelPlacement : public DLevelStreaming
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DLevelPlacement(const FObjectInitializer& Initializer);
		auto GetInstanceId() const -> const FGuid& { return InstanceId; }
		auto GetInitialTarget() const -> ELevelPlacementTarget { return InitialTarget; }
		ENGINE_API auto SetInitialTarget(ELevelPlacementTarget Target) -> bool;
		auto IsRequiredAtStartup() const -> bool { return InitialTarget == ELevelPlacementTarget::VisibleAtStartup; }
		auto ShouldBeLoaded() const -> bool { return LoadRequested.value_or(InitialTarget != ELevelPlacementTarget::Unloaded); }
		auto ShouldBeVisible() const -> bool { return VisibilityRequested.value_or(InitialTarget == ELevelPlacementTarget::Visible || IsRequiredAtStartup()); }
		ENGINE_API auto SetShouldBeLoaded(bool bLoaded) -> void;
		ENGINE_API auto SetShouldBeVisible(bool bVisible) -> void;
		auto GetRequestedTarget() const -> ELevelPlacementTarget override
		{
			if (!ShouldBeLoaded()) return ELevelPlacementTarget::Unloaded;
			return ShouldBeVisible() ? ELevelPlacementTarget::Visible : ELevelPlacementTarget::LoadedHidden;
		}

	private:
		DPROPERTY(ReadOnly, NonTransactional)
		FGuid InstanceId;
		auto BeginPlacementEdit() -> bool override;
		auto ResetTarget() -> void override
		{
			LoadRequested.reset();
			VisibilityRequested.reset();
		}
		DPROPERTY(ReadOnly)
		ELevelPlacementTarget InitialTarget = ELevelPlacementTarget::Unloaded;
		std::optional<bool> LoadRequested, VisibilityRequested;
	};
}
