#include "Engine/World.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionSubsystem.h"
#include "Actors/PlayerController.h"
#include "WorldOperation.h"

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
		if (Host->Operation == DWorld::EOperation::Streaming || (State != EState::Unloaded && State != EState::FailedToLoad)) return false;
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
				DWorld::FOperationScope Scope(*Host, DWorld::EOperation::Streaming);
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

	auto DWorld::CreateWorldPartition() -> DWorldPartition*
	{
		if (!WorldPartition) WorldPartition = NewObject<DWorldPartition>(this, "WorldPartition");
		return WorldPartition.Get();
	}

	auto DWorldPartitionCell::UpdateDemand(std::span<const FWorldPartitionStreamingSource> Sources) -> void
	{
		bool Loaded = false, Visible = false;
		for (const auto& Source : Sources)
		{
			const FVector2 Position(Source.Location);
			if (!std::isfinite(Position.x) || !std::isfinite(Position.y) || !std::isfinite(Source.Radius) || Source.Radius < 0.) continue;
			const auto Delta = Position - glm::clamp(Position, BoundsMin, BoundsMax);
			if (std::hypot(Delta.x, Delta.y) > Source.Radius) continue;
			Loaded = true;
			if (Source.TargetState == EStreamingSourceTargetState::Activated) { Visible = true; break; }
		}
		if (Loaded != ShouldBeLoaded()) SetShouldBeLoaded(Loaded);
		if (Visible != ShouldBeVisible()) SetShouldBeVisible(Visible);
	}

	auto DWorld::PrepareStartupLevels() -> std::expected<bool, std::string>
	{
		CheckGameThread();
		if (Operation != EOperation::Idle || PlayState != EWorldPlayState::Stopped || !IsPersistentLevelActive()
			|| !CanDispatchSubsystems() || (WorldType != EWorldType::Game && WorldType != EWorldType::PIE))
			return std::unexpected("Startup requires an active, stopped Game or PIE World.");

		FOperationScope Scope(*this, EOperation::Streaming);
		const bool bBlock = WorldType == EWorldType::PIE;
		uint32 Remaining = UINT32_MAX;
		auto Required = [](const auto& Entry) {
			return Entry && Entry->IsRequiredAtStartup() && !Cast<DWorldPartitionCell>(Entry.Get());
		};
		const auto Entries = StreamingLevels;
		for (const auto& Entry : Entries)
		{
			if (!Required(Entry)) continue;
			while (!Entry->IsLevelVisible())
			{
				const auto Before = Entry->GetCurrentState();
				Entry->UpdateStreamingState(*this, Remaining, bBlock);
				if (Entry->GetCurrentState() == EState::FailedToLoad) return std::unexpected(Entry->GetLastError());
				if (!CanDispatchSubsystems() || Entry->DetermineTargetState() != ELevelPlacementTarget::Visible
					|| Entry->GetCurrentState() == EState::Unloaded
					|| (Before == Entry->GetCurrentState() && (bBlock || Before != EState::Loading)))
					return std::unexpected("Startup activation interrupted for " + Entry->GetWorldAsset().ToSoftObjectPath().ToString());
				if (!bBlock) break;
			}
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
		if (StreamingLevels.empty() || !IsPersistentLevelActive() || !CanDispatchSubsystems() || Operation != EOperation::Idle) return;
		if (WorldType != EWorldType::Game && WorldType != EWorldType::PIE) return;
		FOperationScope Scope(*this, EOperation::Streaming);
		const auto Entries = StreamingLevels;
		uint32 Remaining = MaxLevelStreamingWorkPerUpdate;
		std::vector<FWorldPartitionStreamingSource> Sources;
		if (WorldPartition)
		{
			if (const auto* Subsystem = GetSubsystem<DWorldPartitionSubsystem>()) Subsystem->GetStreamingSources(Sources);
			else if (const auto* Controller = GetLocalPlayerController()) Controller->GetStreamingSources(Sources);
		}
		for (const auto& Entry : Entries)
		{
			if (!CanDispatchSubsystems()) break;
			if (auto* Cell = Cast<DWorldPartitionCell>(Entry.Get()))
			{
				Cell->UpdateDemand(Sources);
				if (WorldPartition && Cell->GetCurrentState() == EState::LoadedNotVisible
					&& Cell->DetermineTargetState() == ELevelPlacementTarget::Visible)
				{
					if (!Remaining || WorldPartition->CellActivationsThisFrame >= WorldPartition->MaxCellActivationsPerFrame) continue;
					++WorldPartition->CellActivationsThisFrame;
				}
			}
			if (Entry) Entry->UpdateStreamingState(*this, Remaining);
		}
	}

	auto DLevelStreaming::UpdateStreamingState(DWorld& Host, uint32& Remaining, bool bBlock) -> void
	{
		const auto Target = Host.IsEndingPlay() ? ELevelPlacementTarget::LoadedHidden : DetermineTargetState();
		try
		{
			if (State == EState::MakingInvisible || ((State == EState::MakingVisible || IsLevelVisible())
				&& Target != ELevelPlacementTarget::Visible))
			{
				if (Remaining && Hide(Host, Remaining) && !ShouldBeLoaded()) Unload(Host);
				return;
			}
			if (Target == ELevelPlacementTarget::Unloaded)
			{
				if (State != EState::Unloaded) Unload(Host);
				return;
			}
			if (State == EState::Unloaded || State == EState::Loading) RequestLevel(Host, bBlock);
			else if (Remaining && Target == ELevelPlacementTarget::Visible
				&& (State == EState::LoadedNotVisible || State == EState::MakingVisible))
				Show(Host, Remaining);
		}
		catch (...)
		{
			const auto Message = DescribeFailure();
			Unload(Host);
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
			if (!Source)
			{
				auto& Manager = GetStreamableManager();
				Residency = bBlock ? Manager.RequestSyncLoad(WorldAsset.ToSoftObjectPath(), DWorld::StaticClass())
					: Manager.RequestAsyncLoad(WorldAsset.ToSoftObjectPath(), {}, DWorld::StaticClass());
			}
			State = EState::Loading;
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
		if (!Instance || !Instance->GetPersistentLevel()) throw std::runtime_error("Map instance has no persistent level.");
		Instance->GetPersistentLevel()->bStreamingInstance = true;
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
		auto* Level = Source.GetPersistentLevel();
		if (WorldType != EWorldType::Editor || Operation != EOperation::Idle || !CanDispatchSubsystems()
			|| !IsPersistentLevelActive() || PlayState != EWorldPlayState::Stopped || !Level || &Source == this
			|| !Source.GetStreamingLevels().empty() || Entry.GetWorldAsset().Get() != &Source
			|| !std::ranges::contains(StreamingLevels, &Entry, &TObjectPtr<DLevelStreaming>::Get)) return false;
		if (Entry.IsLevelVisible()) return Entry.GetLoadedLevel() == Level;
		if (Level->GetWorld() && Level->GetWorld() != this) return false;

		FOperationScope Scope(*this, EOperation::Streaming);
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
			uint32 Remaining = UINT32_MAX;
			if (CanDispatchSubsystems()) Entry.Show(*this, Remaining);
			if (Entry.IsLevelVisible() && CanDispatchSubsystems()) return true;
		}
		catch (...)
		{
			Entry.Unload(*this);
			throw;
		}
		Entry.Unload(*this);
		return false;
	}

	auto DWorld::AddStreamingLevelToWorld(DLevelStreaming& Entry, uint32& Remaining) -> bool
	{
		auto* Level = Entry.GetLoadedLevel();
		if (Level->GetWorld()) return AddToWorld(Level, Remaining, &Entry);
		Entry.ActivationOrder = ++StreamingActivationOrder;
		DLevel* Before = nullptr;
		const auto Placement = std::ranges::find(StreamingLevels, &Entry, &TObjectPtr<DLevelStreaming>::Get);
		for (auto Next = std::next(Placement); Next != StreamingLevels.end(); ++Next)
			if (*Next && ((*Next)->IsLevelVisible() || (*Next)->State == EState::MakingVisible))
			{
				Before = (*Next)->GetLoadedLevel();
				break;
			}
		return AddToWorld(Level, Remaining, &Entry, Before);
	}

	auto DLevelStreaming::Show(DWorld& Host, uint32& Remaining) -> void
	{
		State = EState::MakingVisible;
		if (!Host.AddStreamingLevelToWorld(*this, Remaining))
		{
			if (!Remaining && Host.CanDispatchSubsystems() && DetermineTargetState() == ELevelPlacementTarget::Visible) return;
			if (Hide(Host, Remaining) && !ShouldBeLoaded()) Unload(Host);
			return;
		}
		State = EState::LoadedVisible;
		Notify(OnLevelShown);
	}

	auto DLevelStreaming::Hide(DWorld& Host, uint32& Remaining) -> bool
	{
		if (State != EState::MakingInvisible)
		{
			bNotifyHidden = IsLevelVisible();
			State = EState::MakingInvisible;
		}
		std::exception_ptr FirstError;
		try { if (!Host.RemoveFromWorld(GetLoadedLevel(), Remaining)) return false; }
		catch (...) { FirstError = std::current_exception(); }
		State = EState::LoadedNotVisible;
		if (std::exchange(bNotifyHidden, false)) Notify(OnLevelHidden);
		if (FirstError) std::rethrow_exception(FirstError);
		return true;
	}

	auto DLevelStreaming::Unload(DWorld& Host) -> void
	{
		if (State == EState::MakingVisible || State == EState::MakingInvisible || IsLevelVisible())
		{
			uint32 Remaining = UINT32_MAX;
			try { Hide(Host, Remaining); }
			catch (...) { DURIN_ERROR("Streaming level teardown failed for {}: {}", GetObjectPath(), DescribeFailure()); }
		}
		const bool bWasLoaded = IsLevelLoaded();
		// The loader can publish the package before the next World tick creates its Level instance.
		const bool bHadPackage = Residency && Residency->GetLoadedPackage();
		if (Host.GetWorldType() == EWorldType::Editor && IsLevelLoaded())
		{
			auto* Level = GetLoadedLevel();
			Level->bStreamingInstance = false;
			Level->SetInstanceTransform(std::nullopt);
		}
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

	auto DWorld::FinishPendingLevelRemovals() -> void
	{
		// Detached levels are absent from Levels but can still own scene resources.
		const auto Entries = StreamingLevels;
		uint32 Remaining = UINT32_MAX;
		for (const auto& Entry : Entries)
			if (Entry && (Entry->State == EState::MakingInvisible
				|| (IsEndingPlay() && Entry->State == EState::MakingVisible)))
				Entry->UpdateStreamingState(*this, Remaining);
	}

	auto DWorld::RetireStreamingLevels() -> void
	{
		auto Entries = StreamingLevels;
		std::ranges::stable_sort(Entries, std::greater{}, [](const auto& Entry) { return Entry ? Entry->ActivationOrder : 0; });
		for (auto& Entry : Entries)
			if (Entry) Entry->Retire(*this);
	}
}
