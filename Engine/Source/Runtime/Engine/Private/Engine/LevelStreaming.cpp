#include "Engine/World.h"
#include "WorldPartition/WorldPartition.h"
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

	DLevelStreaming::DLevelStreaming(const FObjectInitializer& Initializer)
		: Super(Initializer), InstanceId(Initializer.Purpose == EObjectConstructionPurpose::RuntimeObject ? FGuid::NewGuid() : FGuid{})
	{
	}

	auto DLevelStreaming::GetLoadedLevel() const -> DLevel*
	{
		return InstanceWorld ? InstanceWorld->GetPersistentLevel() : nullptr;
	}

	auto DLevelStreaming::BeginPlacementEdit() -> bool
	{
		auto* Host = Cast<DWorld>(GetOuter());
		if (!Host || Host->GetWorldType() != EWorldType::Editor
			|| !std::ranges::contains(Host->GetStreamingLevels(), this, &TObjectPtr<DLevelStreaming>::Get)) return false;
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
		// Generated IDs and PIE cell content are tied to the original source path.
		if (Cast<DWorldPartitionCell>(this) && WorldAsset.ToSoftObjectPath().IsTopLevelAsset()) return false;
		const bool bEditing = BeginPlacementEdit();
		WorldAsset = Asset;
		State = EState::Unloaded;
		LastError.clear();
		if (bEditing) PostEditChange();
		return true;
	}

	auto DLevelStreaming::SetInitialTarget(ELevelPlacementTarget Target) -> bool
	{
		CheckGameThread();
		if (Target > ELevelPlacementTarget::VisibleAtStartup || State != EState::Unloaded) return false;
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

	auto DLevelStreaming::SetShouldBeLoaded(bool bLoaded) -> void
	{
		CheckGameThread();
		LoadRequested = bLoaded;
		if (State == EState::FailedToLoad)
		{
			State = EState::Unloaded;
			LastError.clear();
		}
	}

	auto DLevelStreaming::SetShouldBeVisible(bool bVisible) -> void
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
		auto Required = [](const auto& Entry) {
			return Entry && Entry->IsRequiredAtStartup() && !Cast<DWorldPartitionCell>(Entry.Get());
		};
		const auto Entries = StreamingLevels;
		for (const auto& Entry : Entries)
		{
			if (!Required(Entry) || Entry->IsLevelVisible()) continue;
			Entry->UpdateStreamingState(*this, bBlock ? EMode::BlockingStartup : EMode::Startup);
			if (Entry->GetCurrentState() == EState::FailedToLoad) return std::unexpected(Entry->GetLastError());
			if (!IsLive() || Entry->DetermineTargetState() != ELevelPlacementTarget::Visible
				|| (!Entry->IsLevelVisible() && (bBlock || Entry->GetCurrentState() != EState::Loading)))
				return std::unexpected("Startup activation interrupted for " + Entry->GetWorldAsset().ToSoftObjectPath().ToString());
		}
		// A later placement's callbacks may withdraw an earlier one.
		bool bReady = true;
		for (const auto& Entry : StreamingLevels)
		{
			if (!Required(Entry)) continue;
			if (Entry->DetermineTargetState() != ELevelPlacementTarget::Visible)
				return std::unexpected("Startup visibility withdrawn for " + Entry->GetWorldAsset().ToSoftObjectPath().ToString());
			bReady &= Entry->IsLevelVisible();
		}
		return bReady;
	}

	auto DWorld::UpdateLevelStreaming() -> void
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (StreamingLevels.empty() || !IsGameWorld() || !CanRun()) return;
		TGuardValue Guard(bUpdatingLevels, true);
		AddToWorldTime = RemoveFromWorldTime = 0;
		if (WorldPartition) return WorldPartition->UpdateStreamingState(*this);
		const auto Count = StreamingLevels.size();
		for (size_t Index = 0; Index < Count && IsLive(); ++Index)
			if (auto* Entry = StreamingLevels[Index].Get()) Entry->UpdateStreamingState(*this);
	}

	auto DLevelStreaming::UpdateStreamingState(DWorld& Host, EUpdateMode Mode, const FTryAdmit& TryAdmit) -> void
	{
		const bool bIncremental = Mode == EUpdateMode::Incremental;
		// A callback may reverse demand at every boundary. Defer a repeated start to the next update.
		bool bStartedLoad = false;
		bool bStartedActivation = false;
		try
		{
			while (Host.IsLive() && State != EState::FailedToLoad)
			{
				const auto Before = State;
				const auto Target = DetermineTargetState();
				if (Target == ELevelPlacementTarget::Unloaded && !IsLevelVisible())
				{
					if (State == EState::Unloaded) return;
					Unload(Host);
				}
				else if (State == EState::Unloaded || State == EState::Loading)
				{
					if (State == EState::Unloaded)
					{
						if (bStartedLoad || (TryAdmit && !TryAdmit(EAdmission::Load))) return;
						bStartedLoad = true;
					}
					RequestLevel(Host, Mode == EUpdateMode::BlockingStartup);
				}
				else if (Target == ELevelPlacementTarget::Visible)
				{
					if (IsLevelVisible() || (bIncremental && Host.AddToWorldTime >= Host.LevelStreamingActorsUpdateTimeLimit)) return;
					if (State == EState::LoadedNotVisible)
					{
						if (bStartedActivation || (TryAdmit && !TryAdmit(EAdmission::Activate))) return;
						bStartedActivation = true;
					}
					Show(Host, bIncremental);
				}
				else if (IsLevelVisible() || State == EState::MakingInvisible) Hide(Host, bIncremental);
				else return;

				if (State == Before || State == EState::MakingVisible || State == EState::MakingInvisible) return;
			}
		}
		catch (...)
		{
			const auto Message = DescribeFailure();
			const auto FailedAsset = WorldAsset;
			Unload(Host);
			// OnLevelUnloaded may have assigned a different map.
			if (WorldAsset != FailedAsset) return;
			LastError = std::format("{} ({}): {}", GetObjectPath(), WorldAsset.ToSoftObjectPath().ToString(), Message);
			State = EState::FailedToLoad;
			DURIN_WARN("{}", LastError);
		}
	}

	auto DLevelStreaming::RequestLevel(DWorld& Host, bool bBlock) -> void
	{
		auto* Cell = Cast<DWorldPartitionCell>(this);
		auto* Source = Cell ? Cell->PlayCellSource.Get() : nullptr;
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
		if (Source == &Host || !Source->GetStreamingLevels().empty()) throw std::runtime_error("Nested streaming maps are unsupported.");
		static uint64 InstanceSerial = 0;
		auto Copy = StaticDuplicateObjectEx({.SourceObject = Source, .DestOuter = this,
			.DestName = FName(std::format("StreamingWorld_{}", ++InstanceSerial)), .ApplyFlags = EObjectFlags::Transient,
			.DuplicateMode = Host.GetWorldType() == EWorldType::PIE ? EDuplicateMode::PIE : EDuplicateMode::Instancing});
		if (!Copy) throw std::runtime_error(ToString(Copy.error()));
		auto* Instance = Cast<DWorld>(*Copy);
		auto* Level = Instance ? Instance->GetPersistentLevel() : nullptr;
		if (!Level) throw std::runtime_error("Map instance has no persistent level.");
		Level->bStreamingInstance = true;
		Level->bRequireFullVisibilityToRender = Cell != nullptr;
		SetLoadedWorld(*Instance);
	}

	auto DLevelStreaming::SetLoadedWorld(DWorld& World) -> void
	{
		World.GetPersistentLevel()->SetInstanceTransform(LevelTransform);
		InstanceWorld = &World;
		State = EState::LoadedNotVisible;
		Notify(OnLevelLoaded);
	}

	auto DWorld::MountEditorLevel(DLevelStreaming& Entry, DWorld& Source) -> bool
	{
		CheckGameThread();
		auto* Level = Source.GetPersistentLevel();
		if (WorldType != EWorldType::Editor || !CanRun() || !Level || &Source == this
			|| !Source.GetStreamingLevels().empty() || Entry.GetWorldAsset().Get() != &Source
			|| !std::ranges::contains(StreamingLevels, &Entry, &TObjectPtr<DLevelStreaming>::Get)) return false;
		if (Entry.IsLevelVisible()) return Entry.GetLoadedLevel() == Level;
		if (Level->GetWorld() && Level->GetWorld() != this) return false;

		TGuardValue Guard(bUpdatingLevels, true);
		// One authored level can be edited through one placement at a time.
		if (Level->GetWorld())
		{
			auto Previous = std::ranges::find_if(StreamingLevels, [Level](const auto& Other) {
				return Other && Other->GetLoadedLevel() == Level;
			});
			if (Previous == StreamingLevels.end()) return false;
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
		if (bConsiderTimeLimit && Host.LevelStreamingUnregisterComponentsTimeLimit > 0
			&& Host.RemoveFromWorldTime >= Host.LevelStreamingUnregisterComponentsTimeLimit) return;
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
		if ((bWasLoaded || bHadPackage) && Cast<DWorldPartitionCell>(this)) RequestGarbageCollection();
	}

	auto DLevelStreaming::Retire(DWorld& Host) -> void
	{
		Unload(Host);
		LoadRequested.reset();
		VisibilityRequested.reset();
		LastError.clear();
	}

	auto DWorld::RetireStreamingLevels() -> void
	{
		if (StreamingLevels.empty()) return;
		TGuardValue Guard(bUpdatingLevels, true);
		const auto Count = StreamingLevels.size();
		for (size_t Index = Count; Index > 0; --Index)
			if (auto* Entry = StreamingLevels[Index - 1].Get()) Entry->Retire(*this);
	}
}
