#include "Engine/World.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionSubsystem.h"
#include "Actors/PlayerController.h"
#include "WorldOperation.h"

#include "Actors/Controller.h"
#include "Actors/Pawn.h"
#include "Components/ActorComponent.h"
#include "DObject/Archive.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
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

	auto DLevelStreaming::SetLevelTransform(const FTransform& Transform) -> void
	{
		Modify();
		LevelTransform = Transform;
		PostEditChange();
	}

	auto DLevelStreaming::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		if (auto* Level = GetLoadedLevel(); Level && Level->GetWorld() && Level->GetWorld()->GetWorldType() == EWorldType::Editor)
			Level->SetInstanceTransform(LevelTransform);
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

	auto DWorld::UpdateLevelStreaming() -> void
	{
		if (StreamingLevels.empty() || !RootLevel || !CanDispatchSubsystems() || Operation != EOperation::Idle) return;
		if (WorldType != EWorldType::Game && WorldType != EWorldType::PIE) return;
		if (PersistentLevel && RootLevel != PersistentLevel) return;
		FOperationScope Scope(*this, EOperation::Streaming);
		const auto Entries = StreamingLevels;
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
					&& Cell->ShouldBeLoaded() && Cell->ShouldBeVisible())
				{
					if (WorldPartition->CellActivationsThisFrame >= WorldPartition->MaxCellActivationsPerFrame) continue;
					++WorldPartition->CellActivationsThisFrame;
				}
			}
			if (!Entry || (Entry->GetCurrentState() == EState::Unloaded && !Entry->ShouldBeLoaded())) continue;
			try { AdvanceStreamingLevel(*Entry); }
			catch (...)
			{
				const std::string Message = DescribeFailure();
				UnloadStreamingLevel(*Entry);
				Entry->LastError = std::format("{} ({}): {}", Entry->GetObjectPath(), Entry->WorldAsset.ToSoftObjectPath().ToString(), Message);
				Entry->State = EState::FailedToLoad;
				DURIN_WARN("{}", Entry->LastError);
			}
		}
	}

	auto DWorld::AdvanceStreamingLevel(DLevelStreaming& Entry) -> void
	{
		if (!Entry.ShouldBeLoaded()) return UnloadStreamingLevel(Entry);
		if (Entry.State == EState::FailedToLoad) return;
		auto* Cell = Cast<DWorldPartitionCell>(&Entry);
		auto* Source = Cell ? Cell->PlayCellSource.Get() : nullptr;
		if (Entry.State == EState::Unloaded)
		{
			// Poll only this consumer's current handle. Canceled generations have no callback into the World.
			if (!Source) Entry.Residency = GetStreamableManager().RequestAsyncLoad(Entry.WorldAsset.ToSoftObjectPath(), {}, DWorld::StaticClass());
			Entry.State = EState::Loading;
			return;
		}
		if (Entry.State == EState::Loading)
		{
			if (!Source)
			{
				if (!Entry.Residency->IsComplete()) return;
				if (const auto& Failure = Entry.Residency->GetError()) throw std::runtime_error(Failure->ToString());
				if (Entry.Residency->WasCanceled()) return UnloadStreamingLevel(Entry);
				Source = Cast<DWorld>(Entry.Residency->GetLoadedAsset());
			}
			if (!Source || !Source->GetPersistentLevel()) throw std::runtime_error("Map has no persistent level.");
			if (Source == this || !Source->GetStreamingLevels().empty()) throw std::runtime_error("Nested streaming maps are unsupported.");
			static uint64 InstanceSerial = 0;
			auto Copy = StaticDuplicateObjectEx({.SourceObject = Source, .DestOuter = &Entry,
				.DestName = FName(std::format("StreamingWorld_{}", ++InstanceSerial)), .ApplyFlags = EObjectFlags::Transient,
				.DuplicateMode = WorldType == EWorldType::PIE ? EDuplicateMode::PIE : EDuplicateMode::Instancing});
			if (!Copy) throw std::runtime_error(ToString(Copy.error()));
			Entry.InstanceWorld = Cast<DWorld>(*Copy);
			Entry.LoadedLevel = Entry.InstanceWorld->GetPersistentLevel();
			auto* Level = Entry.GetLoadedLevel();
			Level->bStreamingInstance = true;
			Level->SetInstanceTransform(Entry.LevelTransform);
			Entry.State = EState::LoadedNotVisible;
			Notify(Entry.OnLevelLoaded);
			return;
		}
		if (!Entry.ShouldBeVisible())
		{
			if (Entry.IsLevelVisible()) HideStreamingLevel(Entry);
			return;
		}
		if (Entry.State == EState::LoadedNotVisible) ShowStreamingLevel(Entry);
	}

	auto DWorld::MountEditorLevel(DLevelStreaming& Entry, DWorld& Source) -> bool
	{
		auto* Level = Source.GetPersistentLevel();
		if (WorldType != EWorldType::Editor || Operation != EOperation::Idle || !CanDispatchSubsystems()
			|| !RootLevel || PlayState != EWorldPlayState::Stopped || !Level || &Source == this
			|| !Source.GetStreamingLevels().empty() || Entry.WorldAsset.Get() != &Source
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
			UnloadStreamingLevel(**Previous);
		}
		Entry.InstanceWorld = &Source;
		Entry.LoadedLevel = Level;
		Entry.State = EState::LoadedNotVisible;
		try
		{
			Level->SetInstanceTransform(Entry.LevelTransform);
			Notify(Entry.OnLevelLoaded);
			if (CanDispatchSubsystems()) ShowStreamingLevel(Entry);
			if (Entry.IsLevelVisible() && CanDispatchSubsystems()) return true;
		}
		catch (...)
		{
			UnloadStreamingLevel(Entry);
			throw;
		}
		UnloadStreamingLevel(Entry);
		return false;
	}

	auto DWorld::ShowStreamingLevel(DLevelStreaming& Entry) -> void
	{
		auto* Level = Entry.GetLoadedLevel();
		Entry.State = EState::MakingVisible;
		Entry.ActivationOrder = ++StreamingActivationOrder;
		AddLevelMembership(Level);
		// Insert in authored order even when loads complete out of order.
		const auto Placement = std::ranges::find(StreamingLevels, &Entry, &TObjectPtr<DLevelStreaming>::Get);
		for (auto Next = std::next(Placement); Next != StreamingLevels.end(); ++Next)
			if (*Next && (*Next)->IsLevelVisible())
			{
				std::rotate(std::ranges::find(Levels, (*Next)->GetLoadedLevel(), &TObjectPtr<DLevel>::Get), Levels.end() - 1, Levels.end());
				break;
			}
		Subsystems.LevelChanged(*Level, true);
		auto ShouldMount = [&] { return CanDispatchSubsystems() && (WorldType == EWorldType::Editor || (Entry.ShouldBeLoaded() && Entry.ShouldBeVisible())); };
		const auto Actors = Level->GetActors();
		for (const auto& Actor : Actors)
		{
			if (!ShouldMount()) break;
			if (Actor && !Actor->IsBeingDestroyed()) Level->ActivateActor(Actor.Get());
		}
		if (HasBegunPlay())
		{
			const auto RegisteredActors = Level->GetActors();
			for (const auto& Actor : RegisteredActors)
			{
				if (!ShouldMount()) break;
				if (Actor && Level->ContainsActor(Actor.Get())) Actor->DispatchBeginPlay();
			}
		}
		if (!ShouldMount())
		{
			HideStreamingLevel(Entry);
			if (!Entry.ShouldBeLoaded()) UnloadStreamingLevel(Entry);
			return;
		}
		Entry.State = EState::LoadedVisible;
		Notify(Entry.OnLevelShown);
	}

	auto DWorld::HideStreamingLevel(DLevelStreaming& Entry) -> void
	{
		auto* Level = Entry.GetLoadedLevel();
		const bool bWasVisible = Entry.IsLevelVisible();
		std::exception_ptr FirstError;
		auto Cleanup = [&](auto&& Callback) {
			try { Callback(); }
			catch (...) { if (!FirstError) FirstError = std::current_exception(); }
		};
		Entry.State = EState::MakingInvisible;
		RemoveLevelMembership(Level);
		// Repair surviving controllers before the departing actors receive EndPlay.
		for (const auto& Candidate : GetActors())
		{
			auto* Controller = Cast<AController>(Candidate.Get());
			if (!Controller) continue;
			auto* Player = Cast<APlayerController>(Controller);
			TObjectPtr<AActor> PreviousView = Player ? Player->GetViewTarget() : nullptr;
			const auto* Pawn = Controller->GetPawn();
			if (Pawn && Pawn->GetLevel() == Level)
			{
				Cleanup([&] { Controller->UnPossess(); });
				if (!ContainsActor(Candidate.Get())) continue;
				auto* Default = GetDefaultPawn();
				if (Player && Player == GetLocalPlayerController() && !Controller->GetPawn() && ContainsActor(Default)
					&& !Default->GetController() && !Default->IsBeingDestroyed())
					Cleanup([&] { Player->Possess(Default); });
				if (!ContainsActor(Candidate.Get())) continue;
				if (Player && ContainsActor(PreviousView.Get())) Player->SetViewTarget(PreviousView.Get());
			}
			if (Player && PreviousView && PreviousView->GetLevel() == Level)
				Player->SetViewTarget(Player->GetPawn());
		}
		const auto Actors = Level->GetActors();
		for (auto It = Actors.rbegin(); It != Actors.rend(); ++It)
		{
			auto* Actor = It->Get();
			if (!Actor || !Level->ContainsActor(Actor)) continue;
			Cleanup([&] { Actor->RouteEndPlay(EEndPlayReason::RemovedFromWorld); });
			if (auto* Controller = Cast<AController>(Actor)) Cleanup([&] { Controller->UnPossess(); });
			Actor->UnregisterTickFunction();
			Timers.ClearAllTimersForObject(Actor);
			for (const auto& Component : Actor->GetComponentsSnapshot())
				if (Component)
				{
					Timers.ClearAllTimersForObject(Component.Get());
					Cleanup([&] { Component->RouteEndPlay(EEndPlayReason::RemovedFromWorld); });
					if (Component->IsRegistered()) Cleanup([&] { Component->UnregisterComponent(); });
				}
		}
		Timers.ClearAllTimersForObject(Level);
		Subsystems.LevelChanged(*Level, false);
		Level->TickRegistry.Reset();
		Level->SetOwningWorld(nullptr);
		Entry.State = EState::LoadedNotVisible;
		if (bWasVisible) Notify(Entry.OnLevelHidden);
		if (FirstError) std::rethrow_exception(FirstError);
	}

	auto DWorld::UnloadStreamingLevel(DLevelStreaming& Entry) -> void
	{
		if (Entry.State == EState::MakingVisible || Entry.IsLevelVisible())
		{
			try { HideStreamingLevel(Entry); }
			catch (...) { DURIN_ERROR("Streaming level teardown failed for {}: {}", Entry.GetObjectPath(), DescribeFailure()); }
		}
		const bool bWasLoaded = Entry.IsLevelLoaded();
		// The loader can publish the package before the next World tick creates its Level instance.
		const bool bHadPackage = Entry.Residency && Entry.Residency->GetLoadedPackage();
		if (WorldType == EWorldType::Editor && Entry.LoadedLevel)
		{
			auto* Level = Entry.GetLoadedLevel();
			Level->bStreamingInstance = false;
			Level->SetInstanceTransform(std::nullopt);
		}
		Entry.LoadedLevel = nullptr;
		Entry.InstanceWorld = nullptr;
		if (Entry.Residency) Entry.Residency->CancelHandle();
		Entry.Residency.reset();
		Entry.State = EState::Unloaded;
		if (bWasLoaded) Notify(Entry.OnLevelUnloaded);
		if ((bWasLoaded || bHadPackage) && Cast<DWorldPartitionCell>(&Entry)) RequestGarbageCollection();
	}

	auto DWorld::RetireStreamingLevels() -> void
	{
		auto Entries = StreamingLevels;
		std::ranges::stable_sort(Entries, std::greater{}, [](const auto& Entry) { return Entry ? Entry->ActivationOrder : 0; });
		for (auto& Entry : Entries)
			if (Entry)
			{
				UnloadStreamingLevel(*Entry);
				if (PersistentLevel) Entry->LoadRequested.reset();
				else Entry->LoadRequested = false;
				Entry->VisibilityRequested.reset();
				Entry->LastError.clear();
			}
	}
}
