#include "Engine/World.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionStreamingPolicy.h"
#include "CoreGlobals.h"
#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"

#include "DObject/Archive.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/StreamableManager.h"
#include "Logging/LogMacros.h"
#include <exception>

namespace Durin
{
	namespace
	{
		using EState = DLevelStreaming::ECurrentState;

		auto DescribeFailure() -> std::string
		{
			try { throw; }
			catch (const std::exception& Error) { return Error.what(); }
			catch (...) { return "Unknown streaming exception"; }
		}

		void Notify(FLevelStreamingEvent& Event)
		{
			try { Event.Broadcast(); }
			catch (const std::exception& Error) { DURIN_ERROR("Level streaming notification failed: {}", Error.what()); }
			catch (...) { DURIN_ERROR("Level streaming notification failed."); }
		}
	}

	DLevelPlacement::DLevelPlacement(const FObjectInitializer& Initializer)
		: Super(Initializer), InstanceId(Initializer.Purpose == EObjectConstructionPurpose::RuntimeObject ? FGuid::NewGuid() : FGuid{})
	{
	}

	auto DLevelStreaming::GetLoadedLevel() const -> DLevel*
	{
		return InstanceWorld ? InstanceWorld->GetPersistentLevel() : nullptr;
	}

	auto DLevelPlacement::BeginPlacementEdit() -> bool
	{
		auto* Host = Cast<DWorld>(GetOuter());
		if (!Host || Host->GetWorldType() != EWorldType::Editor
			|| !std::ranges::contains(Host->GetLevelPlacements(), this, &TObjectPtr<DLevelPlacement>::Get)) return false;
		SetFlags(EObjectFlags::Transactional);
		Modify();
		return true;
	}

	auto DLevelStreaming::SetWorldAsset(const TSoftObjectPtr<DWorld>& Asset) -> bool
	{
		CheckGameThread();
		const auto* Host = Cast<DWorld>(GetOuter());
		const auto& Path = Asset.ToSoftObjectPath();
		if (!Host || !Path.IsTopLevelAsset() || Path.ToString() == Host->GetObjectPath()) return false;
		if (Asset == WorldAsset) return true;
		if (State != EState::Unloaded && State != EState::FailedToLoad) return false;
		const bool bEditing = BeginPlacementEdit();
		WorldAsset = Asset;
		State = EState::Unloaded;
		LastError.clear();
		if (bEditing) PostEditChange();
		return true;
	}

	auto DLevelPlacement::SetInitialTarget(ELevelPlacementTarget Target) -> bool
	{
		CheckGameThread();
		if (Target > ELevelPlacementTarget::VisibleAtStartup || GetCurrentState() != EState::Unloaded) return false;
		if (InitialTarget == Target) return true;
		const bool bEditing = BeginPlacementEdit();
		InitialTarget = Target;
		if (bEditing) PostEditChange();
		return true;
	}

	auto DLevelStreaming::SetLevelTransform(const FTransform& Transform) -> bool
	{
		CheckGameThread();
		const auto* Host = Cast<DWorld>(GetOuter());
		if (State != EState::Unloaded && State != EState::FailedToLoad
			&& (!Host || Host->GetWorldType() != EWorldType::Editor || !IsLevelVisible())) return false;
		const bool bEditing = BeginPlacementEdit();
		LevelTransform = Transform;
		if (bEditing) PostEditChange();
		return true;
	}

	auto DLevelStreaming::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		auto* Host = Cast<DWorld>(GetOuter());
		if (Host && Host->GetWorldType() == EWorldType::Editor && IsLevelVisible())
		{
			// Undo can restore a different source after the new source was mounted.
			if (WorldAsset.Get() != InstanceWorld.Get())
			{
				CheckGameThread();
				TGuardValue Guard(Host->bUpdatingLevels, true);
				Unload(*Host);
			}
			else GetLoadedLevel()->SetInstanceTransform(LevelTransform);
		}
		Super::PostEditChangeProperty(Event);
	}

	auto DLevelPlacement::SetShouldBeLoaded(bool bLoaded) -> void
	{
		CheckGameThread();
		LoadRequested = bLoaded;
		ClearLoadFailure();
	}

	auto DLevelStreaming::ClearLoadFailure() -> void
	{
		if (State == EState::FailedToLoad)
		{
			State = EState::Unloaded;
			LastError.clear();
		}
	}

	auto DLevelPlacement::SetShouldBeVisible(bool bVisible) -> void
	{
		CheckGameThread();
		VisibilityRequested = bVisible;
	}

	auto DWorld::PrepareStartupLevels() -> std::expected<bool, std::string>
	{
		CheckGameThread();
		if (!IsGameWorld() || !CanRun()) return std::unexpected("Startup requires an idle Game or PIE World with an active level.");

		TGuardValue Guard(bUpdatingLevels, true);
		const bool bBlock = WorldType == EWorldType::PIE;
		using EMode = DLevelStreaming::EUpdateMode;
		const auto Entries = LevelPlacements;
		for (const auto& Entry : Entries)
		{
			if (!Entry->IsRequiredAtStartup() || Entry->IsLevelVisible()) continue;
			Entry->UpdateStreamingState(*this, bBlock ? EMode::BlockingStartup : EMode::Startup);
			if (Entry->GetCurrentState() == EState::FailedToLoad) return std::unexpected(Entry->GetLastError());
			if (!IsLive() || Entry->GetRequestedTarget() != ELevelPlacementTarget::Visible
				|| (!Entry->IsLevelVisible() && (bBlock || Entry->GetCurrentState() != EState::Loading)))
				return std::unexpected("Startup activation interrupted for " + Entry->GetWorldAsset().ToSoftObjectPath().ToString());
		}
		// A later placement's callbacks may withdraw an earlier one.
		bool bReady = true;
		for (const auto& Entry : LevelPlacements)
		{
			if (!Entry->IsRequiredAtStartup()) continue;
			if (Entry->GetRequestedTarget() != ELevelPlacementTarget::Visible)
				return std::unexpected("Startup visibility withdrawn for " + Entry->GetWorldAsset().ToSoftObjectPath().ToString());
			bReady &= Entry->IsLevelVisible();
		}
		return bReady;
	}

	auto DWorld::UpdateLevelStreaming() -> void
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (!IsGameWorld() || !CanRun()) return;
		TGuardValue Guard(bUpdatingLevels, true);
		AddToWorldTime = RemoveFromWorldTime = 0;

		FWorldPartitionStreamingPolicy Policy;
		const auto Pending = Policy.Prepare(*this, ParticipatingCells);
		const auto Count = LevelPlacements.size();
		for (size_t Index = 0; Index < Count && IsLive(); ++Index)
			if (auto* Entry = LevelPlacements[Index].Get()) Entry->UpdateStreamingState(*this);
		for (const auto& Work : Pending)
		{
			if (!IsLive()) break;
			Work.Streamer->UpdateStreamingState(*this, DLevelStreaming::EUpdateMode::Incremental, [&](auto Action) {
				return Policy.Admit(Work, Action, CellActivationsThisFrame);
			});
		}
		// Keep hidden residents and finish withdrawals before dropping membership.
		std::erase_if(ParticipatingCells, [](const auto& Entry) {
			return !Entry->ShouldBeLoaded() && Entry->GetCurrentState() == EState::Unloaded;
		});
	}

	auto DLevelStreaming::GetNextAction() const -> EAction
	{
		const auto Target = GetRequestedTarget();
		switch (State)
		{
		case EState::Unloaded: return Target == ELevelPlacementTarget::Unloaded ? EAction::None : EAction::Load;
		case EState::Loading: return Target == ELevelPlacementTarget::Unloaded ? EAction::Unload : EAction::Poll;
		case EState::LoadedNotVisible:
			if (Target == ELevelPlacementTarget::Unloaded) return EAction::Unload;
			return Target == ELevelPlacementTarget::Visible ? EAction::Activate : EAction::None;
		case EState::LoadedVisible: return Target == ELevelPlacementTarget::Visible ? EAction::None : EAction::Hide;
		// Finish an in-flight World operation before reconsidering demand.
		case EState::MakingVisible: return EAction::ContinueActivation;
		case EState::MakingInvisible: return EAction::Hide;
		case EState::FailedToLoad: return EAction::None;
		}
		return EAction::None;
	}

	auto DLevelStreaming::CanAdvance(const DWorld& Host, EUpdateMode Mode, EAction Action) const -> bool
	{
		if (Action == EAction::None || !Host.IsLive()) return false;
		if (Mode != EUpdateMode::Incremental) return true;
		if (Action == EAction::Activate || Action == EAction::ContinueActivation) return Host.CanAddToWorld();
		if (Action == EAction::Hide) return Host.CanRemoveFromWorld();
		return true;
	}

	auto DLevelStreaming::Advance(DWorld& Host, EUpdateMode Mode, EAction Action) -> bool
	{
		const bool bIncremental = Mode == EUpdateMode::Incremental;
		const auto Before = State;
		try
		{
			switch (Action)
			{
			case EAction::Load:
			case EAction::Poll: RequestLevel(Host, Mode == EUpdateMode::BlockingStartup); break;
			case EAction::Activate:
			case EAction::ContinueActivation: Show(Host, bIncremental); break;
			case EAction::Hide: Hide(Host, bIncremental); break;
			case EAction::Unload: Unload(Host); break;
			case EAction::None: return false;
			}
			return State != Before && State != EState::MakingVisible && State != EState::MakingInvisible;
		}
		catch (...)
		{
			const auto Message = DescribeFailure();
			const auto FailedAsset = WorldAsset;
			Unload(Host);
			// OnLevelUnloaded may have assigned a different map.
			if (WorldAsset != FailedAsset) return false;
			LastError = std::format("{} ({}): {}", GetObjectPath(), WorldAsset.ToSoftObjectPath().ToString(), Message);
			State = EState::FailedToLoad;
			DURIN_WARN("{}", LastError);
			return false;
		}
	}

	auto DLevelStreaming::RequestLevel(DWorld& Host, bool bBlock) -> void
	{
		auto* Source = GetPlaySource();
		if (State == EState::Unloaded)
		{
			State = EState::Loading;
			if (!Source)
			{
				auto& Manager = GetStreamableManager();
				Residency = bBlock ? Manager.RequestSyncLoad(WorldAsset.ToSoftObjectPath(), DWorld::StaticClass())
					: Manager.RequestAsyncLoad(WorldAsset.ToSoftObjectPath(), {}, DWorld::StaticClass());
			}
			return;
		}
		// Only the current handle may publish. Canceled requests have no callback into the host.
		if (!Source)
		{
			if (!Residency || Residency->WasCanceled()) return Unload(Host);
			if (!Residency->IsComplete()) return;
			if (const auto& Failure = Residency->GetError()) throw std::runtime_error(Failure->ToString());
			Source = Cast<DWorld>(Residency->GetLoadedAsset());
		}
		if (!Source || !Source->GetPersistentLevel()) throw std::runtime_error("Map has no persistent level.");
		if (Source == &Host || Source->HasStreamingContent()) throw std::runtime_error("Nested streaming maps are unsupported.");
		static uint64 InstanceSerial = 0;
		auto Copy = StaticDuplicateObjectEx({.SourceObject = Source, .DestOuter = this,
			.DestName = FName(std::format("StreamingWorld_{}", ++InstanceSerial)), .ApplyFlags = EObjectFlags::Transient,
			.DuplicateMode = Host.GetWorldType() == EWorldType::PIE ? EDuplicateMode::PIE : EDuplicateMode::Instancing});
		if (!Copy) throw std::runtime_error(ToString(Copy.error()));
		auto* Instance = Cast<DWorld>(*Copy);
		auto* Level = Instance ? Instance->GetPersistentLevel() : nullptr;
		if (!Level) throw std::runtime_error("Map instance has no persistent level.");
		Level->bStreamingInstance = true;
		Level->bRequireFullVisibilityToRender = RequiresFullVisibility();
		SetLoadedWorld(*Instance);
	}

	auto DLevelStreaming::SetLoadedWorld(DWorld& World) -> void
	{
		World.GetPersistentLevel()->SetInstanceTransform(LevelTransform);
		InstanceWorld = &World;
		State = EState::LoadedNotVisible;
		Notify(OnLevelLoaded);
	}

	auto DWorld::MountEditorLevel(DLevelPlacement& Entry, DWorld& Source) -> bool
	{
		CheckGameThread();
		auto* Level = Source.GetPersistentLevel();
		if (WorldType != EWorldType::Editor || !CanRun() || !Level || &Source == this
			|| Source.HasStreamingContent() || Entry.GetWorldAsset().Get() != &Source
			|| !std::ranges::contains(LevelPlacements, &Entry, &TObjectPtr<DLevelPlacement>::Get)) return false;
		if (Entry.IsLevelVisible()) return Entry.GetLoadedLevel() == Level;
		if (Level->GetWorld() && Level->GetWorld() != this) return false;

		TGuardValue Guard(bUpdatingLevels, true);
		// One authored level can be edited through one placement at a time.
		if (Level->GetWorld())
		{
			auto Previous = std::ranges::find_if(LevelPlacements, [Level](const auto& Other) {
				return Other && Other->GetLoadedLevel() == Level;
			});
			if (Previous == LevelPlacements.end()) return false;
			(*Previous)->Unload(*this);
		}
		try
		{
			Entry.SetLoadedWorld(Source);
			if (IsLive()) Entry.Show(*this);
			if (Entry.IsLevelVisible() && IsLive()) return true;
		}
		catch (...)
		{
			Entry.Unload(*this);
			throw;
		}
		Entry.Unload(*this);
		return false;
	}

	auto DLevelStreaming::Show(DWorld& Host, bool bConsiderTimeLimit) -> void
	{
		State = EState::MakingVisible;
		auto* Level = GetLoadedLevel();
		Host.AddToWorld(Level, bConsiderTimeLimit);
		if (!Level->IsVisible()) return;
		State = EState::LoadedVisible;
		Notify(OnLevelShown);
	}

	auto DLevelStreaming::Hide(DWorld& Host, bool bConsiderTimeLimit) -> void
	{
		// Forced cleanup can withdraw an incomplete addition that never announced visibility.
		const bool bWasShown = State != EState::MakingVisible;
		State = EState::MakingInvisible;
		auto* Level = GetLoadedLevel();
		std::exception_ptr FirstError;
		try { Host.RemoveFromWorld(Level, bConsiderTimeLimit); }
		catch (...) { FirstError = std::current_exception(); }
		if (!Level->GetWorld())
		{
			State = EState::LoadedNotVisible;
			if (bWasShown) Notify(OnLevelHidden);
		}
		if (FirstError) std::rethrow_exception(FirstError);
	}

	auto DLevelStreaming::Unload(DWorld& Host) -> void
	{
		if (State == EState::MakingVisible || State == EState::MakingInvisible || IsLevelVisible())
		{
			try { Hide(Host); }
			catch (...) { DURIN_ERROR("Streaming level teardown failed for {}: {}", GetObjectPath(), DescribeFailure()); }
		}
		const bool bWasLoaded = IsLevelLoaded();
		// The loader can publish the package before the next World tick creates its Level instance.
		const bool bHadPackage = Residency && Residency->GetLoadedAsset();
		if (Host.GetWorldType() == EWorldType::Editor && bWasLoaded)
		{
			auto* Level = GetLoadedLevel();
			Level->bStreamingInstance = false;
			Level->SetInstanceTransform(std::nullopt);
		}
		// Only runtime duplicates belong to the placement. Incoming references must not retain an evicted instance.
		else if (bWasLoaded) MarkObjectHierarchyAsGarbage(InstanceWorld.Get());
		InstanceWorld = nullptr;
		if (Residency) Residency->CancelHandle();
		Residency.reset();
		State = EState::Unloaded;
		if (bWasLoaded) Notify(OnLevelUnloaded);
		if (bWasLoaded || bHadPackage) OnContentReleased();
	}

	auto DLevelStreaming::Retire(DWorld& Host) -> void
	{
		Unload(Host);
		ResetTarget();
		LastError.clear();
	}

	auto DWorld::RetireStreamingLevels() -> void
	{
		TGuardValue Guard(bUpdatingLevels, true);
		for (const auto& Entry : ParticipatingCells) Entry->Retire(*this);
		ParticipatingCells.clear();
		const auto Count = LevelPlacements.size();
		for (size_t Index = Count; Index > 0; --Index)
			if (auto* Entry = LevelPlacements[Index - 1].Get()) Entry->Retire(*this);
	}
}
